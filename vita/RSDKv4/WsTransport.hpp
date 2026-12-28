// Minimal WebSocket client. TLS through mbedtls; define VS_PLAIN for local tests.
#pragma once
#include "VsProtocol.hpp"
#include <netdb.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/time.h>
#include <unistd.h>
#ifndef VS_PLAIN
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#include <mbedtls/entropy.h>
#include <mbedtls/ctr_drbg.h>
#ifdef __3DS__
#include <3ds.h>
#define VS_CA_PATH "sdmc:/3ds/sonic2/cacert.pem"
#else
#include <psp2/kernel/rng.h>
#define VS_CA_PATH "app0:cacert.pem"
#endif
#endif

namespace vs {
#ifndef VS_PLAIN
inline int randomBytes(void *o, size_t n) {
#ifdef __3DS__
    return PS_GenerateRandomBytes(o, n) < 0 ? -1 : 0;
#else
    for (unsigned char *p = (unsigned char *)o; n;) { size_t c = n > 64 ? 64 : n; if (sceKernelGetRandomNumber(p, c) < 0) return -1; p += c; n -= c; }
    return 0;
#endif
}
#endif
struct WsTransport : Transport {
    std::string host, caPath;
    int port = 443, fd = -1;
    std::string buf;
#ifndef VS_PLAIN
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_x509_crt ca;
    mbedtls_ctr_drbg_context rng;
    static int random(void *, unsigned char *o, size_t n) { return randomBytes(o, n); }
    static int tx(void *c, const unsigned char *d, size_t n) { int r = ::send(*(int *)c, d, n, 0); return r < 0 ? -1 : r; }
    static int rx(void *c, unsigned char *d, size_t n) { int r = ::recv(*(int *)c, d, n, 0); return r < 0 ? -1 : r; }
#endif

    int rawWrite(const char *d, size_t n) {
#ifdef VS_PLAIN
        return ::send(fd, d, n, 0);
#else
        return mbedtls_ssl_write(&ssl, (const unsigned char *)d, n);
#endif
    }
    int rawRead(char *d, size_t n) {
#ifdef VS_PLAIN
        return ::recv(fd, d, n, 0);
#else
        return mbedtls_ssl_read(&ssl, (unsigned char *)d, n);
#endif
    }
    bool writeAll(const std::string &s) {
        for (size_t o = 0; o < s.size();) { int r = rawWrite(s.data() + o, s.size() - o); if (r <= 0) return false; o += r; }
        return true;
    }
    bool readable() {
#ifndef VS_PLAIN
        if (mbedtls_ssl_get_bytes_avail(&ssl)) return true;
#endif
        fd_set set; FD_ZERO(&set); FD_SET(fd, &set);
        timeval tv = { 0, 0 };
        return select(fd + 1, &set, 0, 0, &tv) > 0;
    }

    std::string error, origin;

    bool fail(const char *what, int code = 0) {
        char t[96];
        if (code) snprintf(t, sizeof(t), "%s (-0x%04X)", what, (unsigned)-code);
        else snprintf(t, sizeof(t), "%s", what);
        error = t;
        close();
        return false;
    }

    // TCP, then TLS
    bool dial() {
        close();
        error.clear();
        addrinfo hints = {}, *res = 0;
        hints.ai_family = AF_INET; hints.ai_socktype = SOCK_STREAM;
        if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) || !res) return fail("Can't look up the server. Is Wi-Fi on?");
        fd = socket(AF_INET, SOCK_STREAM, 0);
        bool ok = fd >= 0 && connect(fd, res->ai_addr, res->ai_addrlen) == 0;
        freeaddrinfo(res);
        if (!ok) return fail("Can't reach the server");
#ifndef VS_PLAIN
        mbedtls_ssl_init(&ssl); mbedtls_ssl_config_init(&conf); mbedtls_x509_crt_init(&ca);
        tls = true;
        mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
        mbedtls_ssl_conf_rng(&conf, random, 0);
        // the server certificate is always checked against cacert.pem
        int r = mbedtls_x509_crt_parse_file(&ca, caPath.c_str());
        if (r < 0) return fail("Can't read cacert.pem", r);
        mbedtls_ssl_conf_ca_chain(&conf, &ca, 0);
        mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_REQUIRED);
        if ((r = mbedtls_ssl_setup(&ssl, &conf)) || (r = mbedtls_ssl_set_hostname(&ssl, host.c_str()))) return fail("TLS setup failed", r);
        mbedtls_ssl_set_bio(&ssl, &fd, tx, rx, 0);
        if ((r = mbedtls_ssl_handshake(&ssl))) return fail("Secure handshake failed", r);
#endif
        return true;
    }

    // one HTTP/1.0 request, so the body simply ends when the server closes
    bool get(const std::string &path, std::string &body) {
        if (!dial()) return false;
        if (!writeAll("GET " + path + " HTTP/1.0\r\nHost: " + host + "\r\n" + (origin.empty() ? "" : "Origin: " + origin + "\r\n") + "\r\n"))
            return fail("Request failed");
        std::string all;
        char tmp[2048];
        int r;
        while (all.size() < 65536 && (r = rawRead(tmp, sizeof(tmp))) > 0) all.append(tmp, r);
        size_t p = all.find("\r\n\r\n");
        if (p == std::string::npos) return fail("No answer from the server");
        if (all.find(" 200") > 12) return fail(("Server said " + all.substr(0, all.find('\r'))).c_str());
        body = all.substr(p + 4);
        close();
        return true;
    }

    bool open(const std::string &path) override {
        std::string first = origin;
        for (const std::string &o : { first, std::string(), "https://" + host }) {
            origin = o;
            if (attempt(path)) return true;
            if (error.find(" 403") == std::string::npos) break;
        }
        origin = first;
        return false;
    }

    bool attempt(const std::string &path) {
        if (!dial()) return false;
        if (!writeAll("GET " + path + " HTTP/1.1\r\nHost: " + host + "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                      "Sec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n" + (origin.empty() ? "" : "Origin: " + origin + "\r\n") + "\r\n"))
            return fail("Request failed");
        std::string head; char c;
        while (head.find("\r\n\r\n") == std::string::npos) {
            if (head.size() > 4096 || rawRead(&c, 1) != 1) return fail("Server closed the connection");
            head += c;
        }
        if (head.compare(0, 12, "HTTP/1.1 101")) return fail(("Server said " + head.substr(0, head.find('\r'))).c_str());
        return true;
    }

    void frame(uint8_t op, const std::string &d) {
        if (fd < 0) return;
        std::string f(1, char(0x80 | op));
        if (d.size() < 126) f += char(0x80 | d.size());
        else { f += char(0x80 | 126); f += char(d.size() >> 8); f += char(d.size() & 255); }
        f.append(4, '\0'); // client frames must be masked; an all zero mask leaves the bytes as is
        f += d;
        writeAll(f);
    }
    void send(const std::string &t) override { frame(1, t); }

    int recv(std::string &out) override {
        if (fd < 0) return -1;
        for (;;) {
            if (buf.size() >= 2) {
                const uint8_t *b = (const uint8_t *)buf.data();
                size_t n = b[1] & 127, h = 2;
                if (n == 127) return -1;
                if (n == 126) { if (buf.size() < 4) n = SIZE_MAX / 2; else { n = b[2] << 8 | b[3]; h = 4; } }
                if (buf.size() >= h + n) {
                    int op = b[0] & 15;
                    std::string data = buf.substr(h, n);
                    buf.erase(0, h + n);
                    if (op == 8) return -1;
                    if (op == 9) { frame(10, data); continue; }
                    if (op != 1) continue;
                    out = data;
                    return 1;
                }
            }
            if (!readable()) return 0;
            char tmp[4096];
            int r = rawRead(tmp, sizeof(tmp));
            if (r <= 0) return -1;
            buf.append(tmp, r);
        }
    }

    bool tls = false;
    void close() override {
#ifndef VS_PLAIN
        if (tls) { mbedtls_ssl_free(&ssl); mbedtls_ssl_config_free(&conf); mbedtls_x509_crt_free(&ca); tls = false; }
#endif
        if (fd >= 0) ::close(fd);
        fd = -1;
        buf.clear();
    }
};
} // namespace vs

// C++ counterpart of the web port's netplay.js, relayed over the matchmaking WebSocket.
// Transport independent so it can be tested on a PC.
#pragma once
#include <string>
#include <deque>
#include <vector>
#include <set>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <cstdio>

#ifdef __3DS__
#define VS_PLATFORM "3DS"
#elif defined(__PS3__)
#define VS_PLATFORM "PS3"
#else
#define VS_PLATFORM "Vita"
#endif

namespace vs {
typedef std::vector<uint8_t> Pkt;

struct Transport {
    virtual bool open(const std::string &path) = 0;
    virtual void send(const std::string &text) = 0;
    virtual int recv(std::string &text) = 0; // 1 message, 0 nothing, -1 closed
    virtual void close() = 0;
    virtual ~Transport() {}
};

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
inline std::string enc(const uint8_t *d, size_t n) {
    std::string o;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = d[i] << 16 | (i + 1 < n ? d[i + 1] << 8 : 0) | (i + 2 < n ? d[i + 2] : 0);
        o += B64[v >> 18]; o += B64[(v >> 12) & 63];
        o += i + 1 < n ? B64[(v >> 6) & 63] : '='; o += i + 2 < n ? B64[v & 63] : '=';
    }
    return o;
}
inline Pkt dec(const std::string &s) {
    Pkt o; uint32_t v = 0; int bits = 0;
    for (char c : s) {
        const char *p = c ? strchr(B64, c) : 0;
        if (!p) continue;
        v = v << 6 | (p - B64); bits += 6;
        if (bits >= 8) { bits -= 8; o.push_back(v >> bits); }
    }
    return o;
}
// the server's messages are flat enough to pick fields out by key
inline std::string field(const std::string &j, const char *key) {
    std::string k = std::string("\"") + key + "\":";
    size_t p = j.find(k);
    if (p == std::string::npos) return "";
    p += k.size();
    if (j[p] == '"') {
        std::string o;
        for (size_t i = p + 1; i < j.size() && j[i] != '"'; ++i) {
            unsigned char c = j[i];
            if (c == '\\' && i + 1 < j.size()) {
                c = j[++i];
                if (c == 'u') { c = strtoul(j.substr(i + 1, 4).c_str(), 0, 16) < 127 ? strtoul(j.substr(i + 1, 4).c_str(), 0, 16) : '?'; i += 4; }
                else if (c == 'n' || c == 't' || c == 'r') c = ' ';
            }
            if ((c & 0xC0) == 0x80) continue;
            o += c >= 32 && c < 127 ? c : '?';
        }
        return o;
    }
    size_t e = j.find_first_of(",}", p);
    return j.substr(p, e - p);
}
inline std::string quote(const std::string &s) {
    std::string o;
    for (char c : s) { if (c == '"' || c == '\\') o += '\\'; if ((unsigned char)c >= 32) o += c; }
    return o;
}
inline std::string urlEncode(const std::string &s) {
    std::string o;
    for (unsigned char c : s) { char h[4]; if (isalnum(c)) o += c; else { sprintf(h, "%%%02X", c); o += h; } }
    return o;
}
// packets are little-endian on the wire, whatever the console
inline uint32_t rd32(const Pkt &p, size_t o) { return p.size() >= o + 4 ? (uint32_t)p[o] | (uint32_t)p[o + 1] << 8 | (uint32_t)p[o + 2] << 16 | (uint32_t)p[o + 3] << 24 : 0; }
inline void wr32(Pkt &p, size_t o, uint32_t v) { for (int i = 0; i < 4; ++i) p[o + i] = v >> (8 * i); }

struct Client {
    Transport &net;
    std::deque<Pkt> inbox; // packets for the engine, in server->client form
    uint32_t myCode, peerCode = 0, roomCode = 0, lastBeat = 0, joinStart = 0, now = 0;
    enum Role { NONE, HOST, GUEST } role = NONE;
    bool paired = false, verifying = false;
    std::set<int> verified, vcopy;
    uint8_t game[7] = { 'S', 'O', 'N', 'I', 'C', '2', 0 };
    std::string name = "Player", rname = VS_PLATFORM " room", peerName, peerPlat;
    bool pub = true;
    std::deque<std::pair<std::string, std::string>> chats; // received: name, text
    std::string reason;

    Client(Transport &t, uint32_t id) : net(t), myCode(id ? id : 1) {}

    Pkt mk(uint8_t h, uint32_t player, uint32_t room, const std::vector<uint32_t> &data = {}) {
        Pkt b(16 + data.size() * 4, 0);
        b[0] = h; memcpy(&b[1], game, 7); wr32(b, 8, player); wr32(b, 12, room);
        for (size_t i = 0; i < data.size(); ++i) wr32(b, 16 + i * 4, data[i]);
        return b;
    }
    void sig(const std::string &d) { net.send("{\"t\":\"sig\",\"d\":{" + d + "}}"); }
    void sendHi() { sig("\"relay\":\"hi\",\"code\":" + std::to_string(myCode) + ",\"plat\":\"" VS_PLATFORM "\",\"n\":\"" + quote(name) + "\""); }
    bool sendChat(const std::string &text) {
        if (!paired) return false;
        sig("\"relay\":\"chat\",\"n\":\"" + quote(name) + "\",\"x\":\"" + quote(text) + "\"");
        return true;
    }
    void sendPkt(Pkt p) {
        while (p.size() > 16 && !p.back()) p.pop_back(); // the receiver zero pads
        sig("\"relay\":\"pkt\",\"p\":\"" + enc(p.data(), p.size()) + "\"");
    }
    void reset() {
        net.close();
        role = NONE; paired = verifying = false; peerCode = roomCode = 0; verified.clear(); vcopy.clear(); inbox.clear();
    }
    void fail(uint8_t header) {
        inbox.push_back(mk(header, header == 0xFF ? peerCode : myCode, roomCode));
        net.close(); role = NONE; paired = false;
    }

    // 0 = this console, 1 = the other player (same room rules as netplay.js hostReceive)
    void deliver(int to, const Pkt &p) { if (to == 0) inbox.push_back(p); else sendPkt(p); }
    void hostReceive(int sender, const Pkt &pkt) {
        uint8_t h = pkt[0];
        if (h == 0xFF) { if (sender == 1) inbox.push_back(mk(0xFF, peerCode, roomCode)); return; }
        if (h != 0x10 && h != 0x11 && h != 0x20) return;
        std::set<int> players = { 0 };
        if (paired) players.insert(1);
        bool release = false; std::vector<uint32_t> codes;
        if (h != 0x10) {
            if (vcopy.empty()) vcopy = players;
            vcopy.insert(sender);
            if (h == 0x11) { verifying = true; verified.insert(sender); }
            else if (!verifying) verified = players;
            if (vcopy == verified) {
                release = true;
                for (int p : verified) { codes.push_back(p ? peerCode : myCode); codes.push_back(0); }
                verified.clear(); vcopy.clear(); verifying = false;
            }
            else deliver(sender, mk(0x20, sender ? peerCode : myCode, roomCode));
        }
        if (h != 0x20) for (int p : players) if (p != sender) deliver(p, pkt);
        if (release) for (int p : players) deliver(p, mk(0x21, p ? peerCode : myCode, roomCode, codes));
    }

    void fromEngine(const Pkt &b) {
        uint8_t h = b[0];
        uint32_t player = rd32(b, 8), room = rd32(b, 12);
        memcpy(game, &b[1], 6);
        if (h == 0x00) {
            if (!player) { if (room == 0x1F2F3F4F) inbox.push_back(mk(0x00, myCode, 0)); return; }
            if (role == HOST && roomCode) {
                inbox.push_back(mk(0x00, myCode, roomCode, paired ? std::vector<uint32_t>{ 2, peerCode, 0 } : std::vector<uint32_t>{ 1 }));
                return;
            }
            if (role != NONE) return;
            role = HOST;
            if (!net.open("/ws/host?mask=" + std::to_string(rd32(b, 16)) + "&bits=" + std::to_string(rd32(b, 20)) + "&name="
                          + urlEncode(name + " [" VS_PLATFORM "]") + "&rname=" + urlEncode(rname) + "&pub=" + (pub ? "1" : "0")))
                fail(0x81);
        }
        else if (h == 0x01) {
            if (role == GUEST) return;
            role = GUEST; roomCode = room; joinStart = 0;
            char hex[16]; sprintf(hex, "%08X", (unsigned)room);
            if (!net.open(std::string("/ws/join/") + hex)) fail(0x81);
        }
        else if (h == 0x10 || h == 0x11 || h == 0x20) {
            if (role == HOST) hostReceive(0, b);
            else if (role == GUEST && paired) sendPkt(b);
        }
        else if (h == 0xFF && paired) sendPkt(b);
    }

    void onMessage(const std::string &m) {
        std::string t = field(m, "t");
        if (t == "hello" && role == HOST) {
            roomCode = strtoul(field(m, "code").c_str(), 0, 16);
            inbox.push_back(mk(0x00, myCode, roomCode, { 1 }));
        }
        else if (t == "hello" && role == GUEST) sendHi();
        else if (t == "error") {
            reason = "Server: " + field(m, "reason");
            if (field(m, "reason") == "full") { inbox.push_back(mk(0x00, myCode, roomCode, { 3 })); net.close(); role = NONE; }
            else fail(0x81);
        }
        else if (t == "peer-joined" && role == HOST) sendHi(); // a web guest only learns we are a Vita from this
        else if (t == "host-left") fail(paired ? 0xFF : 0x81);
        else if (t == "peer-left" && paired) fail(0xFF);
        else if (t == "sig") {
            std::string r = field(m, "relay");
            if (r == "hi" && !paired) {
                paired = true; peerCode = strtoul(field(m, "code").c_str(), 0, 10);
                peerName = field(m, "n"); peerPlat = field(m, "plat").empty() ? "Web" : field(m, "plat");
                if (role == HOST) { inbox.push_back(mk(0x01, peerCode, roomCode)); }
                else inbox.push_back(mk(0x00, myCode, roomCode, { 2, peerCode, 0 }));
            }
            else if (r == "chat" && paired) {
                peerName = field(m, "n");
                chats.push_back(std::make_pair(peerName, field(m, "x")));
            }
            else if (r == "pkt" && paired) {
                Pkt p = dec(field(m, "p"));
                if (p.size() < 16) return;
                if (role == HOST) hostReceive(1, p);
                else inbox.push_back(p);
            }
        }
        // WebRTC offers and candidates from a web player are ignored: we answer with "hi"
    }

    void poll(uint32_t ms) {
        now = ms;
        if (role == NONE) return;
        if (role == GUEST && !joinStart) joinStart = ms ? ms : 1;
        std::string m; int r;
        while (role != NONE && (r = net.recv(m)) != 0) {
            if (r < 0) { fail(paired ? 0xFF : 0x81); return; }
            onMessage(m);
        }
        if (role == HOST && roomCode && now - lastBeat > 30000) {
            lastBeat = now;
            net.send("{\"t\":\"hb\",\"name\":\"" + quote(name) + " [" VS_PLATFORM "]\",\"rname\":\"" + quote(rname) + "\",\"pub\":" + (pub ? "true" : "false") + "}");
        }
        if (role == GUEST && !paired && now - joinStart > 20000) { reason = "The host never answered"; fail(0x81); }
    }
};
} // namespace vs

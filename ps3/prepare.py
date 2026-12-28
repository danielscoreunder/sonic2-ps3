#!/usr/bin/env python3
"""Builds ./src: RSDKv4 base + the Vita changes + the PS3 changes."""
import pathlib, re, shutil, subprocess
ROOT = pathlib.Path(__file__).resolve().parent.parent
BASE = "31eb802fc9ae9d23700e240a7ab6963be2f0c737"

def sub(path, old, new, count=None):
    text = path.read_text()
    found = text.count(old)
    if found == 0 or (count is not None and found != count):
        raise SystemExit(f"{path.name}: expected {count or 'some'} of {old!r}, found {found}")
    path.write_text(text.replace(old, new))

def port(src):
    r = src / "RSDKv4"
    # main.cpp first: its Vita start-up block needs a PS3 version
    main = r / "main.cpp"
    text = main.read_text()
    start = text.index("#ifdef __vita__\n#include <psp2/touch.h>")
    end = text.index("\n#endif", start) + len("\n#endif")
    ps3 = '''#ifdef __PS3__
#include <sys/stat.h>
#include <net/net.h>
#include <sysmodule/sysmodule.h>
#include <sys/process.h>
// the default main thread stack is far too small for the engine (the Vita build asks for 1 MB too)
SYS_PROCESS_PARAM(1001, 0x100000);
void ps3Boot(const char *step);
static void InitVita()
{
    remove(BASE_PATH "boot.txt");
    ps3Boot("main reached");
    mkdir(BASE_PATH "mods", 0777);
    int UnpackScripts(const std::string &base);
    UnpackScripts(BASE_PATH);
    sysModuleLoad(SYSMODULE_NET);
    netInitialize();
    ps3Boot("network ready");
}
#define sceKernelExitProcess(x) exit(x)
#else
'''
    main.write_text(text[:start] + ps3 + text[start:end] + "\n#endif" + text[end:])

    engine = (r / "RetroEngine.cpp").read_text(errors="surrogateescape")
    for needed in ("void OpenDevMenuVita()", "vitaui::update()", "vitaui::draw()", "vglSwapBuffers("):
        if needed not in engine:
            raise SystemExit(f"RetroEngine.cpp is missing {needed}")

    boot = """#ifdef __PS3__
    ps3Boot("starting engine");
#endif
    Engine.Init();
#ifdef __PS3__
    ps3Boot(Engine.running ? "engine ready" : "engine stopped (is Data.rsdk in USRDIR?)");
#endif
"""
    sub(main, "    Engine.Init();\n", boot, 1)

    skip = {"VitaOverlay.cpp", "main.cpp"}
    for f in list(r.rglob("*.cpp")) + list(r.rglob("*.hpp")):
        t = f.read_text(errors="surrogateescape")
        if f.name == "main.cpp":
            head, tail = t.split("int main(", 1)
            t = head + "int main(" + tail.replace("#ifdef __vita__", "#if defined(__vita__) || defined(__PS3__)")
        elif f.name not in skip:
            t = re.sub(r"#ifdef __vita__", "#if defined(__vita__) || defined(__PS3__)", t)
            t = re.sub(r"#ifndef __vita__", "#if !defined(__vita__) && !defined(__PS3__)", t)
            t = re.sub(r"(!?)defined\(__vita__\)",
                       lambda m: "(!defined(__vita__) && !defined(__PS3__))" if m[1] else "(defined(__vita__) || defined(__PS3__))", t)
        f.write_text(t, errors="surrogateescape")

    sub(r / "RetroEngine.hpp", '"ux0:data/sonic2vita/"', '"/dev_hdd0/game/SONIC2PS3/USRDIR/"')
    sub(r / "Drawing.cpp", "960, 544", "PS3_W, PS3_H")
    sub(r / "Drawing.cpp", "displaySettings.width  = 960;", "displaySettings.width  = PS3_W;")
    sub(r / "Drawing.cpp", "displaySettings.height = 544;", "displaySettings.height = PS3_H;")
    # PS3 paths have no ':', so test for a leading slash
    sub(r / "Reader.cpp", "!strchr(filePathBuf, ':')", "filePathBuf[0] != '/'")

    # PS3 toolchain: std::string must be included, and its vorbisfile has no OV_CALLBACKS_NOCLOSE
    # (all four callbacks are assigned right afterwards anyway)
    sub(r / "RetroEngine.hpp", "#include <cmath>\n", "#include <cmath>\n#include <string>\n")
    sub(r / "Audio.cpp", "ov_callbacks callbacks = OV_CALLBACKS_NOCLOSE;", "ov_callbacks callbacks;")

    # big-endian audio
    a = r / "Audio.cpp"
    sub(a, ", 0, 2, 1", ", 1, 2, 1")
    a.write_text(re.sub(r"AUDIO_S16\b", "AUDIO_S16SYS", a.read_text()))

    lobby = r / "Lobby3DS.cpp"
    sub(lobby, '"ux0:data/sonic2vita/online.txt"', 'BASE_PATH "online.txt"')
    sub(lobby, "#include <SDL.h>\n", '#include <SDL.h>\n#include "RetroEngine.hpp"\n')
    sub(r / "WsTransport.hpp", '"app0:cacert.pem"', '"/dev_hdd0/game/SONIC2PS3/USRDIR/cacert.pem"')
    # PSL1GHT has no getaddrinfo
    w = r / "WsTransport.hpp"
    t = w.read_text()
    s = t.index("        addrinfo hints = {}")
    e = t.index("        if (!ok) return fail(\"Can't reach the server\");", s)
    w.write_text(t[:s] + '''        hostent *he = gethostbyname(host.c_str());
        if (!he) return fail("Can't look up the server. Is the network on?");
        sockaddr_in sa;
        memset(&sa, 0, sizeof(sa));
        sa.sin_family = AF_INET;
        sa.sin_port = htons(port);
        memcpy(&sa.sin_addr, he->h_addr_list[0], 4);
        fd = socket(AF_INET, SOCK_STREAM, 0);
        bool ok = fd >= 0 && connect(fd, (sockaddr *)&sa, sizeof(sa)) == 0;
''' + t[e:])

    # the wire format is little-endian; swap every 32-bit word of the engine's packet
    n = r / "NetworkingVita.cpp"
    sub(n, "class NetworkSession\n", '''static void wireOrder(void *packet, size_t size)
{
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    unsigned char *p = (unsigned char *)packet;
    for (size_t i = 8; i + 4 <= size; i += 4) std::swap(p[i], p[i + 3]), std::swap(p[i + 1], p[i + 2]);
#endif
}

class NetworkSession
''')
    sub(n, "        SDL_LockMutex(lock);\n        outgoing.push_back(p);", "        wireOrder(p.data(), p.size());\n        SDL_LockMutex(lock);\n        outgoing.push_back(p);")
    sub(n, "                waitingForPing = false;", "                wireOrder(&read_msg_, sizeof(ServerPacket));\n                waitingForPing = false;")

    vita = (r / "VitaOverlay.cpp").read_text()
    font = vita[vita.index("static const unsigned char font[]"):]
    font = font[:font.index("};") + 2].replace("static const unsigned char font[]", "extern const unsigned char ps3Font[]")
    (r / "PS3Font.cpp").write_text(font + "\n")
    (r / "VitaOverlay.cpp").unlink()
    for f in ("SoftGL.cpp", "PS3Overlay.cpp"):
        shutil.copy(ROOT / "ps3" / f, r / f)

def main():
    src = ROOT / "src"
    if src.exists():
        shutil.rmtree(src)
    run = lambda *a: subprocess.run(a, check=True)
    run("git", "clone", "https://github.com/RSDKModding/RSDKv4-Decompilation", str(src))
    run("git", "-C", str(src), "checkout", BASE)
    run("git", "-C", str(src), "submodule", "update", "--init", "--recursive")
    run("git", "-C", str(src), "apply", str(ROOT / "vita" / "engine.patch"))
    # the snapshot's RetroEngine.cpp is older than engine.patch (no dev menu, menu drawing or
    # special stage speed-up), so the patched file is kept
    shutil.copytree(ROOT / "vita" / "RSDKv4", src / "RSDKv4", dirs_exist_ok=True,
                    ignore=shutil.ignore_patterns("RetroEngine.cpp"))
    port(src)
    print("src/ is ready")

if __name__ == "__main__":
    main()

#if defined(__3DS__) || defined(__vita__)
#ifdef __3DS__
#include <3ds.h>
#else
#include <SDL.h>
#include "VitaOverlay.hpp"
#endif
#include <stdio.h>
#include <string>
#include <vector>
#include <deque>
#include "WsTransport.hpp"
#include "Lobby3DS.hpp"

namespace lobby {
#define SERVER "sonic2-mp.danielscoreunder.workers.dev"
#ifdef __vita__
// these stand in for what libctru provides on the 3DS
typedef SDL_mutex *LightLock;
static void LightLock_Init(LightLock *l) { *l = SDL_CreateMutex(); }
static void LightLock_Lock(LightLock *l) { SDL_LockMutex(*l); }
static void LightLock_Unlock(LightLock *l) { SDL_UnlockMutex(*l); }
#define SETTINGS "ux0:data/sonic2vita/online.txt"
#else
#define SETTINGS "sdmc:/3ds/sonic2/online.txt"
#endif

struct Room { std::string code, title, host; int players, max; };
struct Line { std::string name, plat, text; };

static LightLock lock;
static volatile bool dirty = true;
static std::string myName = "Player", myRoom = VS_PLATFORM " room", site = "https://rapid-pine-3a03.danielscoreunder.workers.dev";
static bool isPublic = true;
// shared with the other threads, under the lock
static std::vector<Room> rooms;
static std::deque<Line> chat;
static std::deque<std::string> outbox;
static std::string status = "Open 2P VS, then host or join.", roomsNote = "Tap REFRESH to list rooms.";
static bool paired = false, fetching = false;
static int unread = 0;
// main thread only
static int tab = 2; // 0 lobby, 1 chat, 2 plain touch pad
static int pendingMode = 0;
static unsigned pendingCode = 0;

static void save()
{
    FILE *f = fopen(SETTINGS, "w");
    if (!f) return;
    fprintf(f, "name=%s\nroom=%s\npublic=%d\nsite=%s\n", myName.c_str(), myRoom.c_str(), isPublic, site.c_str());
    fclose(f);
}
static void load()
{
    FILE *f = fopen(SETTINGS, "r");
    if (!f) { save(); return; }
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        std::string s = line;
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
        size_t e = s.find('=');
        if (e == std::string::npos) continue;
        std::string k = s.substr(0, e), v = s.substr(e + 1);
        if (k == "name" && !v.empty()) myName = v.substr(0, 17);
        if (k == "room") myRoom = v.substr(0, 24);
        if (k == "public") isPublic = v != "0";
        if (k == "site") site = v;
    }
    fclose(f);
}

static void say(const std::string &s)
{
    LightLock_Lock(&lock);
    if (status != s) { status = s; dirty = true; }
    LightLock_Unlock(&lock);
}
static void addChat(const std::string &name, const std::string &plat, const std::string &text)
{
    chat.push_back({ name, plat, text });
    if (chat.size() > 40) chat.pop_front();
    dirty = true;
}

static const char *color(const std::string &plat) { return plat == "3DS" ? "31" : plat == "Vita" ? "35" : plat == "PS3" ? "32" : "36"; }
// "Name [Vita]" -> name and platform; anything unmarked is a web player
static void splitTag(std::string &name, std::string &plat)
{
    plat = "Web";
    for (const char *p : { "3DS", "Vita", "PS3" }) {
        std::string t = std::string(" [") + p + "]";
        if (name.size() > t.size() && name.compare(name.size() - t.size(), t.size(), t) == 0) {
            name.resize(name.size() - t.size());
            plat = p;
        }
    }
}

// ---------- room list ----------
static void fetchRooms(void *)
{
    vs::WsTransport net;
    net.host   = SERVER;
    net.caPath = VS_CA_PATH;
    std::string body;
    bool ok = false;
    for (const std::string &o : { site, std::string(), std::string("https://" SERVER) }) {
        net.origin = o;
        ok         = net.get("/api/rooms", body);
        if (ok || net.error.find(" 403") == std::string::npos) break;
    }
    std::vector<Room> found;
    size_t p = body.find('[');
    while (ok && p != std::string::npos && (p = body.find('{', p)) != std::string::npos) {
        // find the matching brace, stepping over strings
        size_t e = p + 1;
        for (bool in = false; e < body.size() && (in || body[e] != '}'); ++e) {
            if (in && body[e] == '\\') ++e;
            else if (body[e] == '"') in = !in;
        }
        std::string o = body.substr(p, e - p + 1);
        found.push_back({ vs::field(o, "code"), vs::field(o, "name"), vs::field(o, "host"), atoi(vs::field(o, "players").c_str()),
                          atoi(vs::field(o, "max").c_str()) });
        p = e;
    }
    LightLock_Lock(&lock);
    rooms     = found;
    roomsNote = !ok ? net.error : found.empty() ? "No public rooms right now." : "";
    fetching  = false;
    dirty     = true;
    LightLock_Unlock(&lock);
}
#ifdef __vita__
static int fetchThread(void *p)
{
    fetchRooms(p);
    return 0;
}
#endif
static void refresh()
{
    LightLock_Lock(&lock);
    bool busy = fetching;
    fetching  = true;
    roomsNote = "Loading...";
    rooms.clear();
    dirty = true;
    LightLock_Unlock(&lock);
    if (busy) return;
#ifdef __3DS__
    s32 prio = 0x30;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    bool started = threadCreate(fetchRooms, NULL, 256 * 1024, prio + 1, -2, true) != NULL;
#else
    SDL_Thread *thread = SDL_CreateThreadWithStackSize(fetchThread, "rooms", 256 * 1024, NULL);
    bool started       = thread != NULL;
    if (thread) SDL_DetachThread(thread);
#endif
    if (!started) {
        LightLock_Lock(&lock);
        fetching  = false;
        roomsNote = "Couldn't start the download.";
        LightLock_Unlock(&lock);
    }
}

// ---------- drawing ----------
static void at(int row, int col, const char *sgr, const std::string &text)
{
#ifdef __vita__
    vitaui::print(row, col, sgr, text);
#else
    printf("\x1b[%d;%dH\x1b[%sm%s\x1b[0m", row + 1, col + 1, sgr, text.c_str());
#endif
}
static void button(int row, int col, int width, const std::string &label, bool lit = true)
{
    std::string s(width - 1, ' ');
    s.replace((s.size() - label.size()) / 2, label.size(), label);
    at(row, col, lit ? "47;30" : "100;37", s);
}
static void draw()
{
    LightLock_Lock(&lock);
    dirty = false;
#ifdef __vita__
    vitaui::clear();
#else
    printf("\x1b[2J");
#endif
    char t[64];
    button(0, 0, 13, "LOBBY", tab == 0);
    snprintf(t, sizeof(t), unread ? "CHAT (%d)" : "CHAT", unread);
    button(0, 13, 14, t, tab == 1);
    #ifdef __vita__
    button(0, 27, 13, "CLOSE", false);
#else
    button(0, 27, 13, "TOUCH", tab == 2);
#endif
    if (tab == 0) {
        at(3, 0, "0", "Name:  " + myName);
        at(3, 34, "47;30", " EDIT ");
        at(5, 0, "0", "Room:  " + myRoom);
        at(5, 34, "47;30", " EDIT ");
        at(7, 0, "0", std::string("Listed: ") + (isPublic ? "PUBLIC" : "PRIVATE"));
        at(7, 34, "47;30", " SWAP ");
        button(9, 0, 13, "HOST");
        button(9, 13, 14, "JOIN CODE");
        button(9, 27, 13, "REFRESH");
        if (!roomsNote.empty()) at(12, 0, "33", roomsNote.substr(0, 80));
        for (size_t i = 0; i < rooms.size() && i < 6; ++i) {
            std::string host = rooms[i].host, plat;
            splitTag(host, plat);
            snprintf(t, sizeof(t), "%-24.24s %s %d/%d", rooms[i].title.c_str(), rooms[i].code.c_str(), rooms[i].players, rooms[i].max);
            at(12 + i * 2, 0, "1", t);
            at(13 + i * 2, 2, "0", host.substr(0, 24) + " \x1b[" + color(plat) + "m[" + plat + "]");
        }
    }
    else if (tab == 1) {
        std::vector<std::string> lines;
        for (const Line &l : chat) {
            std::string head = l.name.substr(0, 17) + " [" + l.plat + "]: ", all = head + l.text;
            for (size_t p = 0; p < all.size(); p += 40) {
                std::string part = all.substr(p, 40);
                if (!p) // color the tag
                    part = l.name.substr(0, 17) + " \x1b[" + color(l.plat) + "m[" + l.plat + "]\x1b[0m" + part.substr(head.size() - 2 < part.size() ? head.size() - 2 : part.size());
                lines.push_back(part);
            }
        }
        size_t from = lines.size() > 18 ? lines.size() - 18 : 0;
        for (size_t i = from; i < lines.size(); ++i) at(3 + i - from, 0, "0", lines[i]);
        if (lines.empty()) at(3, 0, "33", paired ? "Connected. Say hi!" : "Chat opens once a player connects.");
        button(22, 0, 40, "TYPE A MESSAGE", paired);
    }
    else {
        at(10, 1, "33", "This screen works as the game's touch");
        at(11, 1, "33", "screen: tap where the button would be.");
    }
    at(24, 0, "32", status.substr(0, 80));
#ifdef __vita__
    at(28, 0, "33", "Circle or Square+Triangle: close");
    LightLock_Unlock(&lock);
    vitaui::flush();
#else
    button(26, 0, 14, "DEV MENU");
    button(26, 28, 13, "REPORT");
    LightLock_Unlock(&lock);
    gfxFlushBuffers();
#endif
}

// ---------- input ----------
static void want(int mode, unsigned code)
{
    pendingMode = mode;
    pendingCode = code;
    say(mode == 1 ? "Hosting. If nothing happens, open 2P VS." : "Joining. If nothing happens, open 2P VS.");
}
static bool join(const std::string &hex)
{
    char *end = 0;
    unsigned code = strtoul(hex.c_str(), &end, 16);
    if (!code || *end || hex.size() > 8) return false;
    want(2, code);
    return true;
}

enum Field { NAME, ROOM, CODE, MESSAGE };
static void apply(int field, const std::string &text)
{
    if (text.empty()) return;
    if (field == NAME) { myName = text.substr(0, 17); save(); }
    else if (field == ROOM) { myRoom = text.substr(0, 24); save(); }
    else if (field == CODE) {
        if (!join(text)) say("A room code is up to 8 characters, 0-9 and A-F.");
    }
    else {
        LightLock_Lock(&lock);
        outbox.push_back(text);
        LightLock_Unlock(&lock);
    }
    dirty = true;
}
#ifdef __3DS__
static std::string type(const char *hint, const std::string &start, int max)
{
    SwkbdState kb;
    char out[256] = { 0 };
    swkbdInit(&kb, SWKBD_TYPE_NORMAL, 2, max);
    swkbdSetHintText(&kb, hint);
    swkbdSetInitialText(&kb, start.c_str());
    SwkbdButton b = swkbdInputText(&kb, out, sizeof(out));
    dirty         = true;
    if (b != SWKBD_BUTTON_CONFIRM) return "";
    std::string s; // printable ASCII only, like everything else on this screen
    for (char *c = out; *c; ++c)
        if (*c >= 32 && *c < 127) s += *c;
    return s;
}
static void ask(int field, const char *hint, const std::string &start, int max) { apply(field, type(hint, start, max)); }
#else
static int asking = -1;
static void ask(int field, const char *hint, const std::string &start, int max)
{
    if (vitaui::openKeyboard(hint, start, max)) asking = field;
}
void keyboardDone(const std::string &text)
{
    if (asking >= 0) apply(asking, text);
    asking = -1;
    dirty  = true;
}
void showTab(int t)
{
    tab   = t;
    dirty = true;
}
#endif

bool touch(int x, int y)
{
    int row = y / 8, col = x / 8;
    if (row < 3) {
        tab = col < 13 ? 0 : col < 27 ? 1 : 2;
        LightLock_Lock(&lock);
        if (tab == 1) unread = 0;
        LightLock_Unlock(&lock);
        dirty = true;
        if (tab == 0) refresh();
        return true;
    }
    if (tab == 2) return false;
    if (tab == 0) {
        if (row >= 3 && row <= 4) ask(NAME, "Your name", myName, 17);
        else if (row >= 5 && row <= 6) ask(ROOM, "Room name", myRoom, 24);
        else if (row >= 7 && row <= 8) { isPublic = !isPublic; save(); dirty = true; }
        else if (row >= 9 && row <= 11) {
            if (col < 13) want(1, 0);
            else if (col < 27) ask(CODE, "Room code", "", 8);
            else refresh();
        }
        else if (row >= 12 && row < 24) {
            LightLock_Lock(&lock);
            size_t i = (row - 12) / 2;
            std::string code = i < rooms.size() ? rooms[i].code : "";
            LightLock_Unlock(&lock);
            if (!code.empty()) join(code);
        }
    }
    else if (row >= 21 && row < 24) {
        LightLock_Lock(&lock);
        bool ok = paired;
        LightLock_Unlock(&lock);
        if (ok) ask(MESSAGE, "Message", "", 100);
    }
    return true;
}

// ---------- engine side ----------
void init()
{
    LightLock_Init(&lock);
#ifdef __3DS__
    consoleInit(GFX_BOTTOM, NULL);
#else
    tab = 0;
#endif
    load();
    draw();
}
void update()
{
    if (dirty) draw();
}
void configure(vs::WsTransport &net, vs::Client &client)
{
    net.origin   = site;
    client.name  = myName;
    client.rname = myRoom;
    client.pub   = isPublic;
    say("Connected to the game. Host or join.");
}
void exchange(vs::WsTransport &net, vs::Client &client)
{
    // a changed name or room applies the next time you host
    if (client.role == vs::Client::NONE) { client.name = myName; client.rname = myRoom; client.pub = isPublic; }

    LightLock_Lock(&lock);
    while (!outbox.empty()) {
        if (client.sendChat(outbox.front())) addChat(client.name, VS_PLATFORM, outbox.front());
        outbox.pop_front();
    }
    while (!client.chats.empty()) {
        addChat(client.chats.front().first, client.peerPlat, client.chats.front().second);
        client.chats.pop_front();
        if (tab != 1) ++unread;
    }
    bool now = client.paired;
    if (now && !paired) chat.clear(), unread = 0;
    paired = now;
    LightLock_Unlock(&lock);

    char code[16];
    snprintf(code, sizeof(code), "%08X", (unsigned)client.roomCode);
    if (client.paired)
        say("Connected to " + (client.peerName.empty() ? "a player" : client.peerName) + " [" + client.peerPlat + "]");
    else if (!net.error.empty()) {
        say(net.error);
        FILE *f = fopen("sdmc:/3ds/sonic2/report.txt", "a");
        if (f) { fprintf(f, "network: %s\n", net.error.c_str()); fclose(f); }
        net.error.clear();
    }
    else if (!client.reason.empty()) {
        say(client.reason);
        client.reason.clear();
    }
    else if (client.role == vs::Client::HOST && client.roomCode)
        say(std::string("Hosting. Room code: ") + code);
}
void disconnected()
{
    LightLock_Lock(&lock);
    paired = false;
    outbox.clear();
    dirty = true;
    LightLock_Unlock(&lock);
}
} // namespace lobby

bool Lobby3DSTake(int *roomCode, int *host)
{
    if (!lobby::pendingMode) return false;
    *roomCode          = lobby::pendingCode;
    *host              = lobby::pendingMode == 1;
    lobby::pendingMode = 0;
    return true;
}
#endif

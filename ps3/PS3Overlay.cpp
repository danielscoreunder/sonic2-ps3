// PS3 video output, button combos, multiplayer menu (same as the Vita's, driven by the pad) and on-screen keyboard
#include "RetroEngine.hpp"
#include "Lobby3DS.hpp"
#include "VitaOverlay.hpp"
#include <vector>
#include <algorithm>

void OpenDevMenuVita();
extern const unsigned char ps3Font[]; // generated from the Vita font by prepare.py

// progress notes in USRDIR/boot.txt, to show how far a start-up got
void ps3Boot(const char *step)
{
    if (FILE *f = fopen(BASE_PATH "boot.txt", "a")) {
        fprintf(f, "%s\n", step);
        fclose(f);
    }
}

static SDL_Window *win;
static SDL_Renderer *ren;
static SDL_Texture *game, *menuTex;
static SDL_GameController *pad;
static uint32_t pixels[240 * 320];
static bool menuOpen = false, combo = false, imeOpen = false;
static std::string imeText, imeTitle;
static int imeMax, key, tab, sel;

namespace vitaui {
static uint32_t color(int code)
{
    switch (code) { // ABGR
        case 30: return 0xFF101010; case 31: return 0xFF6B6BFF; case 32: return 0xFF70E070; case 33: return 0xFF60D0F0;
        case 35: return 0xFFFF92C7; case 36: return 0xFFF7C34F; case 37: return 0xFFFFFFFF; case 47: return 0xFFE0E0E0; case 100: return 0xFF707070;
    }
    return 0xFFF0F0F0;
}
static const uint32_t BACK = 0xE8301808;
void clear() { for (uint32_t &p : pixels) p = BACK; }
void print(int row, int col, const char *sgr, const std::string &text)
{
    uint32_t fg = color(37), bg = BACK;
    auto set = [&](const char *c) {
        while (*c) {
            int n = atoi(c);
            if (n == 0) fg = color(37), bg = BACK;
            else if (n >= 40) bg = color(n);
            else if (n >= 30) fg = color(n);
            while (*c && *c != ';') ++c;
            if (*c) ++c;
        }
    };
    set(sgr);
    for (size_t i = 0; i < text.size(); ++i) {
        unsigned char ch = text[i];
        if (ch == 27) {
            size_t e = text.find('m', i);
            if (e == std::string::npos) break;
            set(text.substr(i + 2, e - i - 2).c_str());
            i = e;
            continue;
        }
        if (col >= 40) col = 0, ++row;
        if (row < 0 || row >= 30) break;
        for (int y = 0; y < 8; ++y)
            for (int x = 0; x < 8; ++x) pixels[(row * 8 + y) * 320 + col * 8 + x] = (ps3Font[ch * 8 + y] & (0x80 >> x)) ? fg : bg;
        ++col;
    }
}
void flush() {}

static const char KEYS[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789.-_!?'()[]:/";
static const int KEYCOUNT = sizeof(KEYS) - 1, PERROW = 13;
static void drawKeyboard()
{
    clear();
    print(2, 1, "33", imeTitle);
    print(5, 1, "47;30", " " + imeText.substr(imeText.size() > 36 ? imeText.size() - 36 : 0) + "_ ");
    for (int i = 0; i < KEYCOUNT; ++i) print(9 + i / PERROW * 2, 1 + i % PERROW * 3, i == key ? "47;30" : "0", std::string(1, KEYS[i]));
    print(23, 1, "32", "Cross: type   Square: delete");
    print(25, 1, "32", "Triangle: space   Start: OK");
    print(27, 1, "32", "Circle: cancel");
}
bool openKeyboard(const char *title, const std::string &start, int max)
{
    if (imeOpen) return false;
    imeTitle = title; imeText = start; imeMax = max; key = 0; imeOpen = true;
    drawKeyboard();
    return true;
}

// The cursor moves between the places the Vita menu reacts to a touch (320 x 240 coordinates)
struct Spot { int x, y, w, h; };
static std::vector<Spot> spots()
{
    std::vector<Spot> s;
    if (tab == 0) {
        s = { { 272, 24, 48, 8 }, { 272, 40, 48, 8 }, { 272, 56, 48, 8 }, { 0, 72, 104, 8 }, { 104, 72, 112, 8 }, { 216, 72, 104, 8 } };
        for (int i = 0; i < 6; ++i) s.push_back({ 0, 96 + i * 16, 320, 16 });
    }
    else
        s = { { 0, 176, 320, 8 } };
    return s;
}
static void showLobby(int t)
{
    tab = t; sel = tab == 0 ? 3 : 0;
    lobby::touch(t ? 160 : 52, 12);
}

void init()
{
    lobby::init();
    for (int i = 0; i < SDL_NumJoysticks() && !pad; ++i)
        if (SDL_IsGameController(i)) pad = SDL_GameControllerOpen(i);
}
bool blocksGame() { return menuOpen || combo || imeOpen; }
bool keyboardActive() { return imeOpen; }

void update()
{
    if (!pad) return;
    SDL_GameControllerUpdate();
    static const SDL_GameControllerButton map[] = { SDL_CONTROLLER_BUTTON_X, SDL_CONTROLLER_BUTTON_Y, SDL_CONTROLLER_BUTTON_BACK,
        SDL_CONTROLLER_BUTTON_START, SDL_CONTROLLER_BUTTON_A, SDL_CONTROLLER_BUTTON_B, SDL_CONTROLLER_BUTTON_DPAD_UP,
        SDL_CONTROLLER_BUTTON_DPAD_DOWN, SDL_CONTROLLER_BUTTON_DPAD_LEFT, SDL_CONTROLLER_BUTTON_DPAD_RIGHT,
        SDL_CONTROLLER_BUTTON_LEFTSHOULDER, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER };
    enum { SQUARE = 1, TRIANGLE = 2, SELECT = 4, START = 8, CROSS = 16, CIRCLE = 32, UP = 64, DOWN = 128, LEFT = 256, RIGHT = 512, L1 = 1024, R1 = 2048 };
    unsigned now = 0;
    for (int i = 0; i < 12; ++i)
        if (SDL_GameControllerGetButton(pad, map[i])) now |= 1u << i;
    static unsigned last = 0;
    unsigned hit = now & ~last;
    last = now;
    if (combo && !now) combo = false;

    if (imeOpen) {
        if (hit & LEFT) key = (key + KEYCOUNT - 1) % KEYCOUNT;
        if (hit & RIGHT) key = (key + 1) % KEYCOUNT;
        if (hit & UP) key = key >= PERROW ? key - PERROW : key;
        if (hit & DOWN) key = std::min(key + PERROW, KEYCOUNT - 1);
        if ((hit & CROSS) && (int)imeText.size() < imeMax) imeText += KEYS[key];
        if ((hit & TRIANGLE) && (int)imeText.size() < imeMax) imeText += ' ';
        if ((hit & SQUARE) && !imeText.empty()) imeText.pop_back();
        if (hit & (START | CIRCLE)) {
            imeOpen = false;
            combo   = true;
            lobby::keyboardDone(hit & CIRCLE ? std::string() : imeText);
            lobby::update();
        }
        else if (hit) drawKeyboard();
        return;
    }

    bool dev = (now & (START | SELECT)) == (START | SELECT) && (hit & (START | SELECT));
    bool menu = (now & (SQUARE | TRIANGLE)) == (SQUARE | TRIANGLE) && (hit & (SQUARE | TRIANGLE));
    if (dev) {
        menuOpen = false; combo = true;
        OpenDevMenuVita();
    }
    if (menu) {
        menuOpen = !menuOpen; combo = true;
        if (menuOpen) showLobby(0);
    }
    if (menuOpen && !menu) {
        if (hit & CIRCLE) menuOpen = false, combo = true;
        if (hit & (L1 | R1)) showLobby(!tab);
        int n = (int)spots().size();
        if (hit & (UP | LEFT)) sel = (sel + n - 1) % n;
        if (hit & (DOWN | RIGHT)) sel = (sel + 1) % n;
        if (hit & CROSS) {
            Spot s = spots()[sel];
            lobby::touch(s.x + s.w / 2, s.y + 4);
        }
    }
    if (menuOpen && !imeOpen) lobby::update();
}
void draw() {} // drawn on top at present time
} // namespace vitaui

void vglInitExtended(int, int, int, int, int)
{
    softgl::resize(PS3_W, PS3_H);
    // the Vita path this follows never starts SDL's video
    if (SDL_InitSubSystem(SDL_INIT_VIDEO)) ps3Boot(SDL_GetError());
    ps3Boot("video started");
    win  = SDL_CreateWindow("Sonic 2", 0, 0, 1280, 720, SDL_WINDOW_FULLSCREEN);
    ren  = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    game = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING, PS3_W, PS3_H);
    menuTex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING, 320, 240);
    SDL_SetTextureBlendMode(menuTex, SDL_BLENDMODE_BLEND);
    Engine.window = win;
    ps3Boot(win && ren && game && menuTex ? "window ready" : SDL_GetError());
}
void vglSwapBuffers(int)
{
    SDL_UpdateTexture(game, NULL, softgl::screen(), PS3_W * 4);
    SDL_RenderClear(ren);
    SDL_RenderCopyEx(ren, game, NULL, NULL, 0, NULL, SDL_FLIP_VERTICAL);
    if (menuOpen) {
        SDL_Rect dst = { 160, 0, 960, 720 };
        SDL_UpdateTexture(menuTex, NULL, pixels, 320 * 4);
        SDL_RenderCopy(ren, menuTex, NULL, &dst);
        if (!imeOpen) {
            vitaui::Spot s = vitaui::spots()[sel];
            SDL_Rect r     = { 160 + s.x * 3, s.y * 3, s.w * 3, s.h * 3 };
            SDL_SetRenderDrawColor(ren, 255, 220, 0, 255);
            for (int i = 0; i < 3; ++i, ++r.x, ++r.y, r.w -= 2, r.h -= 2) SDL_RenderDrawRect(ren, &r);
            SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
        }
    }
    SDL_RenderPresent(ren);
    static bool first = true;
    if (first) ps3Boot("first frame shown"), first = false;
}

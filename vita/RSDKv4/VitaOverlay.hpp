// The Vita's button combos and the multiplayer menu drawn over the game
#pragma once
#ifdef __vita__
#include <string>
namespace vitaui {
void init();
void update();            // once a frame: combos, touch and the on-screen keyboard
void draw();              // after the game has drawn, before the swap
bool blocksGame();        // the game gets no input while the menu or a combo is active
bool keyboardActive();
void clear();
void print(int row, int col, const char *sgr, const std::string &text);
void flush();
bool openKeyboard(const char *title, const std::string &start, int max);
}
#endif

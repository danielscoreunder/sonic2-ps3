// The website's multiplayer lobby, on the touch screen
#pragma once
#include <string>
#if defined(__3DS__) || defined(__vita__)
namespace vs { struct WsTransport; struct Client; }
namespace lobby {
void init();
void update();                  // main thread, once a frame: redraws if something changed
bool touch(int x, int y);       // true if the menu used the touch
void configure(vs::WsTransport &net, vs::Client &client); // network thread
void exchange(vs::WsTransport &net, vs::Client &client);
void disconnected();
#ifdef __vita__
void keyboardDone(const std::string &text);
void showTab(int t);
#endif
}
bool Lobby3DSTake(int *roomCode, int *host);
#endif

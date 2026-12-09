// Shared state between the USER, GDI, DirectDraw and sound modules.
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "host.h"
#include "vfs.h"

namespace emu {

inline std::string dos_upper(const std::string& s) { return dos::upper(s); }

struct Desktop {
    int width = 640, height = 480, bpp = 8;
    int cursorX = 320, cursorY = 240;
    uint32_t palette[256] = {};          // 0x00RRGGBB, the hardware palette
    std::vector<uint8_t> screen;         // what GDI draws on the desktop (8-bit)
    bool dirty = true;
};
extern Desktop g_desk;

struct Window {
    uint32_t hwnd = 0, parent = 0, wndProc = 0, style = 0, exStyle = 0, classStyle = 0;
    std::string cls, title;
    int x = 0, y = 0, w = 0, h = 0;
    bool visible = false;
};
struct Msg {
    uint32_t hwnd, msg, wp, lp, time, x, y;
};

Window* window(uint32_t hwnd);
uint32_t topWindow();
void postMessage(uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp);
uint32_t sendMessage(uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp);
void hostEvent(const host::Event& e);
bool translateMessage(const Msg& keyMsg);
std::string guestFormat(const std::string& fmt, uint32_t argp);

uint32_t windowDC(uint32_t hwnd);  // gdi32.cpp
void presentIfDirty();             // display.cpp
void markDirty();
void pumpAudio();                  // mss.cpp: runs end-of-sample callbacks on the game thread
extern std::function<void()> g_onClose, g_onForcedQuit;

}  // namespace emu

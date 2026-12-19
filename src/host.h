// Platform layer (SDL2, or headless for automated testing).
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace host {

struct Event {
    enum Type { None, Quit, MouseMove, MouseDown, MouseUp, KeyDown, KeyUp, Text, Drop } type = None;
    int x = 0, y = 0;     // game screen coordinates
    int button = 0;       // 1 left, 2 right
    int vk = 0;           // Windows virtual key code
    bool repeat = false;
    bool alt = false, shift = false, ctrl = false;
    std::string text;
};

bool init(const std::string& title, bool headless);
void shutdown();
bool poll(Event& ev);
void wait(int ms);
uint64_t ticks();
bool isHeadless();

// Shows a w*h 0xAARRGGBB frame, scaled to the window with the aspect ratio kept.
void present(const uint32_t* argb, int w, int h);
void showCursor(bool show);
void setIcon(const uint32_t* argb, int w, int h);

// Headless testing: scripted input and screenshots (see main.cpp for the script format).
void loadScript(const std::string& path);
void saveScreenshot(const std::string& path);

// Audio: the mixer callback fills interleaved stereo 16-bit frames (runs on the audio thread).
using MixFn = void (*)(int16_t* out, int frames);
bool audioStart(int rate, MixFn mix);
void audioStop();

void errorBox(const std::string& title, const std::string& msg);
// MB_OK / MB_OKCANCEL / MB_YESNO ... style message box; returns the Windows IDxxx code
uint32_t messageBox(const std::string& title, const std::string& text, uint32_t type);
// native file picker for the CD image; returns empty if cancelled
std::string pickFile(const std::string& title);
// macOS: give the .app bundle this icon in Finder (once per app copy). False elsewhere.
bool setAppFileIcon(const uint32_t* argb, int w, int h);

}  // namespace host

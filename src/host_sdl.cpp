// SDL2 platform layer, plus a headless mode for automated testing.
#include <SDL.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <fstream>
#include <sstream>
#include <thread>

#include "host.h"

namespace host {

static bool g_headless = false;
static SDL_Window* g_win = nullptr;
static SDL_Renderer* g_ren = nullptr;
static SDL_Texture* g_tex = nullptr;     // game frame, nearest-sampled
static SDL_Texture* g_big = nullptr;     // integer-upscaled frame, linear-sampled to the window
static int g_texW = 0, g_texH = 0, g_bigK = 0;
static int g_gameW = 640, g_gameH = 480;
static SDL_Rect g_view{0, 0, 640, 480};  // where the game is drawn, in window coordinates
static bool g_cursorVisible = true;
static std::vector<uint32_t> g_last;     // last presented frame (screenshots)
static int g_scriptMX = -1000, g_scriptMY = -1000;
static int g_huntShots = 0;              // "hunt" script command: shoot at the next big moving target
static std::vector<uint32_t> g_huntPrev;
static std::deque<Event> g_pending;

// Testing aid: finds a large moving thing (a near duck) between two frames and clicks its centre.
static void huntStep(const uint32_t* f, int w, int h) {
    if (g_huntShots <= 0) return;
    if (g_huntPrev.size() != (size_t)w * h) { g_huntPrev.assign(f, f + (size_t)w * h); return; }
    int best = 0, bx = 0, by = 0;
    for (int cy = 0; cy < 300; cy += 16)
        for (int cx = 0; cx < w - 32; cx += 16) {
            if (std::abs(cx + 16 - g_scriptMX) < 40 && std::abs(cy + 16 - g_scriptMY) < 40) continue;
            int n = 0, sx = 0, sy = 0;
            for (int y = cy; y < cy + 32 && y < h; y++)
                for (int x = cx; x < cx + 32; x++) {
                    size_t i = (size_t)y * w + x;
                    uint32_t a = f[i], b = g_huntPrev[i];
                    int d = std::abs((int)((a >> 16) & 255) - (int)((b >> 16) & 255)) + std::abs((int)((a >> 8) & 255) - (int)((b >> 8) & 255)) +
                            std::abs((int)(a & 255) - (int)(b & 255));
                    if (d > 90) { n++; sx += x; sy += y; }  // ignore the slow palette fades of dawn and dusk
                }
            if (n > best) { best = n; bx = sx / std::max(1, n); by = sy / std::max(1, n); }
        }
    g_huntPrev.assign(f, f + (size_t)w * h);
    if (best < 90) return;
    fprintf(stderr, "[script] hunt: firing at %d,%d (%d changed pixels)\n", bx, by, best);
    Event e;
    e.button = 1;
    e.x = g_scriptMX = bx;
    e.y = g_scriptMY = by;
    e.type = Event::MouseMove; g_pending.push_back(e);
    e.type = Event::MouseDown; g_pending.push_back(e);
    e.type = Event::MouseUp; g_pending.push_back(e);
    g_huntShots--;
}
static int g_lastW = 0, g_lastH = 0;
static auto g_t0 = std::chrono::steady_clock::now();
static double g_speed = 1.0;

bool isHeadless() { return g_headless; }

uint64_t ticks() {
    auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - g_t0).count();
    return (uint64_t)(g_speed * (double)us / 1000.0);
}

bool init(const std::string& title, bool headless) {
    g_headless = headless;
    if (const char* s = getenv("DUCK_SPEED")) g_speed = std::max(0.1, atof(s));
    if (headless) return SDL_Init(0) == 0;
    SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
#ifdef SDL_HINT_WINDOWS_DPI_AWARENESS
    SDL_SetHint(SDL_HINT_WINDOWS_DPI_AWARENESS, "permonitorv2");
#endif
    SDL_SetHint(SDL_HINT_MAC_CTRL_CLICK_EMULATE_RIGHT_CLICK, "1");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_EVENTS) != 0) return false;
    // A 4:3 window about 80% of the screen height.
    int wh = 720;
    SDL_DisplayMode dm;
    if (SDL_GetDesktopDisplayMode(0, &dm) == 0) wh = std::max(480, (int)(dm.h * 0.8));
    int ww = wh * 4 / 3;
    g_win = SDL_CreateWindow(title.c_str(), SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, ww, wh,
                             SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    if (!g_win) return false;
    SDL_SetWindowMinimumSize(g_win, 320, 240);
    g_ren = SDL_CreateRenderer(g_win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_TARGETTEXTURE);
    if (!g_ren) g_ren = SDL_CreateRenderer(g_win, -1, 0);
    if (!g_ren) return false;
    SDL_StartTextInput();
    return true;
}

void setIcon(const uint32_t* argb, int w, int h) {
    if (!g_win) return;
    SDL_Surface* s = SDL_CreateRGBSurfaceWithFormatFrom((void*)argb, w, h, 32, w * 4, SDL_PIXELFORMAT_ARGB8888);
    if (s) { SDL_SetWindowIcon(g_win, s); SDL_FreeSurface(s); }
}

void shutdown() {
    audioStop();
    if (g_big) SDL_DestroyTexture(g_big);
    if (g_tex) SDL_DestroyTexture(g_tex);
    if (g_ren) SDL_DestroyRenderer(g_ren);
    if (g_win) SDL_DestroyWindow(g_win);
    SDL_Quit();
}

void showCursor(bool show) {
    g_cursorVisible = show;
    if (!g_headless) SDL_ShowCursor(show ? SDL_ENABLE : SDL_DISABLE);
}

static void toggleFullscreen() {
    Uint32 fl = SDL_GetWindowFlags(g_win);
    SDL_SetWindowFullscreen(g_win, (fl & SDL_WINDOW_FULLSCREEN_DESKTOP) ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP);
}

static int vkFromSdl(SDL_Keycode k) {
    if (k >= SDLK_a && k <= SDLK_z) return 'A' + (k - SDLK_a);
    if (k >= SDLK_0 && k <= SDLK_9) return '0' + (k - SDLK_0);
    if (k >= SDLK_F1 && k <= SDLK_F12) return 0x70 + (k - SDLK_F1);
    if (k >= SDLK_KP_1 && k <= SDLK_KP_9) return 0x61 + (k - SDLK_KP_1);
    switch (k) {
        case SDLK_BACKSPACE: return 0x08;
        case SDLK_TAB: return 0x09;
        case SDLK_RETURN: case SDLK_KP_ENTER: return 0x0d;
        case SDLK_LSHIFT: case SDLK_RSHIFT: return 0x10;
        case SDLK_LCTRL: case SDLK_RCTRL: return 0x11;
        case SDLK_LALT: case SDLK_RALT: return 0x12;
        case SDLK_PAUSE: return 0x13;
        case SDLK_CAPSLOCK: return 0x14;
        case SDLK_ESCAPE: return 0x1b;
        case SDLK_SPACE: return 0x20;
        case SDLK_PAGEUP: return 0x21;
        case SDLK_PAGEDOWN: return 0x22;
        case SDLK_END: return 0x23;
        case SDLK_HOME: return 0x24;
        case SDLK_LEFT: return 0x25;
        case SDLK_UP: return 0x26;
        case SDLK_RIGHT: return 0x27;
        case SDLK_DOWN: return 0x28;
        case SDLK_INSERT: return 0x2d;
        case SDLK_DELETE: return 0x2e;
        case SDLK_KP_0: return 0x60;
        case SDLK_KP_MULTIPLY: return 0x6a;
        case SDLK_KP_PLUS: return 0x6b;
        case SDLK_KP_MINUS: return 0x6d;
        case SDLK_KP_PERIOD: return 0x6e;
        case SDLK_KP_DIVIDE: return 0x6f;
        case SDLK_SEMICOLON: return 0xba;
        case SDLK_EQUALS: return 0xbb;
        case SDLK_COMMA: return 0xbc;
        case SDLK_MINUS: return 0xbd;
        case SDLK_PERIOD: return 0xbe;
        case SDLK_SLASH: return 0xbf;
        case SDLK_BACKQUOTE: return 0xc0;
        case SDLK_LEFTBRACKET: return 0xdb;
        case SDLK_BACKSLASH: return 0xdc;
        case SDLK_RIGHTBRACKET: return 0xdd;
        case SDLK_QUOTE: return 0xde;
    }
    return 0;
}

// window point -> game pixel
static void toGame(int wx, int wy, int& x, int& y) {
    int winW, winH, outW, outH;
    SDL_GetWindowSize(g_win, &winW, &winH);
    SDL_GetRendererOutputSize(g_ren, &outW, &outH);
    double sx = winW ? (double)outW / winW : 1, sy = winH ? (double)outH / winH : 1;
    double px = wx * sx, py = wy * sy;
    x = g_view.w ? (int)std::floor((px - g_view.x) * g_gameW / g_view.w) : 0;
    y = g_view.h ? (int)std::floor((py - g_view.y) * g_gameH / g_view.h) : 0;
    x = std::max(0, std::min(g_gameW - 1, x));
    y = std::max(0, std::min(g_gameH - 1, y));
}

// ------------------------------------------------------------------------------- headless scripting
struct Cmd {
    std::string op;
    std::vector<std::string> args;
};
static std::deque<Cmd> g_script;
static uint64_t g_scriptAt = 0;

void loadScript(const std::string& path) {
    std::ifstream f(path);
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream ss(line);
        Cmd c;
        ss >> c.op;
        std::string a;
        if (c.op == "text" || c.op == "type") { std::getline(ss, a); if (!a.empty() && a[0] == ' ') a = a.substr(1); c.args.push_back(a); }
        else while (ss >> a) c.args.push_back(a);
        g_script.push_back(c);
    }
}

static int vkByName(const std::string& n) {
    if (n.size() == 1) return toupper((unsigned char)n[0]);
    static const std::pair<const char*, int> names[] = {{"enter", 13}, {"esc", 27}, {"space", 32}, {"tab", 9}, {"bs", 8},
                                                        {"left", 0x25}, {"up", 0x26}, {"right", 0x27}, {"down", 0x28},
                                                        {"f1", 0x70}, {"f2", 0x71}, {"f3", 0x72}, {"f10", 0x79}};
    for (auto& p : names) if (n == p.first) return p.second;
    return atoi(n.c_str());
}

static void runScript() {
    while (!g_script.empty() && ticks() >= g_scriptAt) {
        Cmd c = g_script.front();
        g_script.pop_front();
        auto num = [&](size_t i) { return i < c.args.size() ? atoi(c.args[i].c_str()) : 0; };
        Event e;
        if (c.op == "wait") g_scriptAt = ticks() + (uint64_t)num(0);
        else if (c.op == "move") { e.type = Event::MouseMove; e.x = g_scriptMX = num(0); e.y = g_scriptMY = num(1); g_pending.push_back(e); }
        else if (c.op == "down" || c.op == "up" || c.op == "click") {
            bool right = c.args.size() > 2 && c.args[2] == "right";
            e.x = g_scriptMX = num(0); e.y = g_scriptMY = num(1); e.button = right ? 2 : 1;
            e.type = Event::MouseMove; g_pending.push_back(e);
            if (c.op != "up") { e.type = Event::MouseDown; g_pending.push_back(e); }
            if (c.op == "click") { g_script.push_front({"up", c.args}); g_scriptAt = ticks() + 80; return; }
            if (c.op == "up") { e.type = Event::MouseUp; g_pending.push_back(e); }
        } else if (c.op == "key") {
            e.vk = vkByName(c.args.empty() ? "" : c.args[0]);
            e.type = Event::KeyDown; g_pending.push_back(e);
            e.type = Event::KeyUp; g_pending.push_back(e);
            if (e.vk == 13 || e.vk == 27 || e.vk == 8) {}  // WM_CHAR comes from TranslateMessage
        } else if (c.op == "type") {  // presses real keys, with Shift for capitals
            std::string t = c.args.empty() ? "" : c.args[0];
            for (unsigned char ch : t) {
                bool up = isupper(ch) != 0;
                Event k;
                if (up) { k.type = Event::KeyDown; k.vk = 0x10; g_pending.push_back(k); }
                k.vk = ch == ' ' ? 0x20 : toupper(ch);
                k.type = Event::KeyDown; g_pending.push_back(k);
                k.type = Event::KeyUp; g_pending.push_back(k);
                if (up) { k.type = Event::KeyUp; k.vk = 0x10; g_pending.push_back(k); }
            }
        } else if (c.op == "text") {
            e.type = Event::Text; e.text = c.args.empty() ? "" : c.args[0]; g_pending.push_back(e);
        } else if (c.op == "hunt") {
            g_huntShots = num(0);
            g_huntPrev.clear();
        } else if (c.op == "shot") saveScreenshot(c.args.empty() ? "shot.bmp" : c.args[0]);
        else if (c.op == "quit") { e.type = Event::Quit; g_pending.push_back(e); }
        else if (c.op == "log") fprintf(stderr, "[script] %s\n", c.args.empty() ? "" : c.args[0].c_str());
    }
}

bool poll(Event& ev) {
    runScript();
    if (!g_pending.empty()) {
        ev = g_pending.front();
        g_pending.pop_front();
        return true;
    }
    if (g_headless) return false;
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        ev = Event();
        SDL_Keymod mod = SDL_GetModState();
        ev.alt = mod & KMOD_ALT;
        ev.shift = mod & KMOD_SHIFT;
        ev.ctrl = mod & KMOD_CTRL;
        switch (e.type) {
            case SDL_QUIT: ev.type = Event::Quit; return true;
            case SDL_MOUSEMOTION:
                ev.type = Event::MouseMove;
                toGame(e.motion.x, e.motion.y, ev.x, ev.y);
                return true;
            case SDL_MOUSEBUTTONDOWN:
            case SDL_MOUSEBUTTONUP:
                if (e.button.button != SDL_BUTTON_LEFT && e.button.button != SDL_BUTTON_RIGHT) continue;
                ev.type = e.type == SDL_MOUSEBUTTONDOWN ? Event::MouseDown : Event::MouseUp;
                ev.button = e.button.button == SDL_BUTTON_LEFT ? 1 : 2;
                toGame(e.button.x, e.button.y, ev.x, ev.y);
                return true;
            case SDL_KEYDOWN:
            case SDL_KEYUP: {
                SDL_Keycode k = e.key.keysym.sym;
                bool down = e.type == SDL_KEYDOWN;
                if (down && ((k == SDLK_RETURN && (mod & KMOD_ALT)) || k == SDLK_F11)) { toggleFullscreen(); continue; }
#ifdef __APPLE__
                if (down && k == SDLK_q && (mod & KMOD_GUI)) { ev.type = Event::Quit; return true; }
                if (down && k == SDLK_f && (mod & KMOD_GUI)) { toggleFullscreen(); continue; }
                if (mod & KMOD_GUI) continue;
#endif
                ev.type = down ? Event::KeyDown : Event::KeyUp;
                ev.vk = vkFromSdl(k);
                ev.repeat = e.key.repeat != 0;
                if (!ev.vk) continue;
                return true;
            }
            case SDL_TEXTINPUT:
                ev.type = Event::Text;
                ev.text = e.text.text;
                return true;
            case SDL_DROPFILE:
                ev.type = Event::Drop;
                ev.text = e.drop.file;
                SDL_free(e.drop.file);
                return true;
            case SDL_WINDOWEVENT:
                if (e.window.event == SDL_WINDOWEVENT_LEAVE) SDL_ShowCursor(SDL_ENABLE);
                if (e.window.event == SDL_WINDOWEVENT_ENTER) SDL_ShowCursor(g_cursorVisible ? SDL_ENABLE : SDL_DISABLE);
                continue;
        }
    }
    return false;
}

void wait(int ms) {
    if (ms <= 0) return;
    if (g_headless || !g_win) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); return; }
    SDL_WaitEventTimeout(nullptr, ms);
}

void present(const uint32_t* argb, int w, int h) {
    huntStep(argb, w, h);
    g_last.assign(argb, argb + (size_t)w * h);
    g_lastW = w;
    g_lastH = h;
    g_gameW = w;
    g_gameH = h;
    if (g_headless || !g_ren) return;
    if (!g_tex || g_texW != w || g_texH != h) {
        if (g_tex) SDL_DestroyTexture(g_tex);
        g_tex = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, w, h);
        SDL_SetTextureScaleMode(g_tex, SDL_ScaleModeNearest);
        g_texW = w;
        g_texH = h;
        g_bigK = 0;
    }
    SDL_UpdateTexture(g_tex, nullptr, argb, w * 4);
    int outW, outH;
    SDL_GetRendererOutputSize(g_ren, &outW, &outH);
    // fit with the original 4:3 shape (pixels are square at 640x480)
    double scale = std::min((double)outW / w, (double)outH / h);
    int vw = (int)std::lround(w * scale), vh = (int)std::lround(h * scale);
    g_view = {(outW - vw) / 2, (outH - vh) / 2, vw, vh};
    // "sharp bilinear": nearest-neighbour to an integer multiple, then smooth to the final size
    int k = std::max(1, (int)std::ceil(scale - 0.01));
    if (k != g_bigK) {
        if (g_big) SDL_DestroyTexture(g_big);
        g_big = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, w * k, h * k);
        if (g_big) SDL_SetTextureScaleMode(g_big, SDL_ScaleModeLinear);
        g_bigK = k;
    }
    SDL_SetRenderDrawColor(g_ren, 0, 0, 0, 255);
    if (g_big && SDL_SetRenderTarget(g_ren, g_big) == 0) {
        SDL_RenderCopy(g_ren, g_tex, nullptr, nullptr);
        SDL_SetRenderTarget(g_ren, nullptr);
        SDL_RenderClear(g_ren);
        SDL_RenderCopy(g_ren, g_big, nullptr, &g_view);
    } else {
        SDL_RenderClear(g_ren);
        SDL_RenderCopy(g_ren, g_tex, nullptr, &g_view);
    }
    SDL_RenderPresent(g_ren);
}

void saveScreenshot(const std::string& path) {
    if (g_last.empty()) return;
    int w = g_lastW, h = g_lastH;
    int rowBytes = (w * 3 + 3) & ~3;
    std::ofstream f(path, std::ios::binary);
    uint32_t dataSize = (uint32_t)(rowBytes * h), fileSize = 54 + dataSize;
    uint8_t hdr[54] = {'B', 'M'};
    memcpy(hdr + 2, &fileSize, 4);
    hdr[10] = 54;
    hdr[14] = 40;
    memcpy(hdr + 18, &w, 4);
    memcpy(hdr + 22, &h, 4);
    hdr[26] = 1;
    hdr[28] = 24;
    memcpy(hdr + 34, &dataSize, 4);
    f.write((const char*)hdr, 54);
    std::vector<uint8_t> row((size_t)rowBytes, 0);
    for (int y = h - 1; y >= 0; y--) {
        for (int x = 0; x < w; x++) {
            uint32_t p = g_last[(size_t)y * w + x];
            row[3 * x] = (uint8_t)p;
            row[3 * x + 1] = (uint8_t)(p >> 8);
            row[3 * x + 2] = (uint8_t)(p >> 16);
        }
        f.write((const char*)row.data(), rowBytes);
    }
}

void errorBox(const std::string& title, const std::string& msg) {
    fprintf(stderr, "%s: %s\n", title.c_str(), msg.c_str());
    if (!g_headless) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, title.c_str(), msg.c_str(), g_win);
}

uint32_t messageBox(const std::string& title, const std::string& text, uint32_t type) {
    // IDOK 1, IDCANCEL 2, IDABORT 3, IDRETRY 4, IDIGNORE 5, IDYES 6, IDNO 7
    std::vector<std::pair<int, const char*>> buttons;
    switch (type) {
        case 1: buttons = {{1, "OK"}, {2, "Cancel"}}; break;
        case 2: buttons = {{3, "Abort"}, {4, "Retry"}, {5, "Ignore"}}; break;
        case 3: buttons = {{6, "Yes"}, {7, "No"}, {2, "Cancel"}}; break;
        case 4: buttons = {{6, "Yes"}, {7, "No"}}; break;
        case 5: buttons = {{4, "Retry"}, {2, "Cancel"}}; break;
        default: buttons = {{1, "OK"}}; break;
    }
    if (g_headless) {
        fprintf(stderr, "MessageBox: %s: %s -> %s\n", title.c_str(), text.c_str(), buttons.back().second);
        return (uint32_t)buttons.back().first;  // the safe choice (Cancel/No) when nobody can answer
    }
    std::vector<SDL_MessageBoxButtonData> bd;
    for (size_t i = 0; i < buttons.size(); i++) {
        Uint32 fl = 0;
        if (i == 0) fl |= SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT;
        if (i + 1 == buttons.size()) fl |= SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT;
        bd.push_back({fl, buttons[i].first, buttons[i].second});
    }
    SDL_MessageBoxData md{SDL_MESSAGEBOX_INFORMATION, g_win, title.c_str(), text.c_str(), (int)bd.size(), bd.data(), nullptr};
    if (SDL_GetWindowFlags(g_win) & SDL_WINDOW_FULLSCREEN_DESKTOP) SDL_SetWindowFullscreen(g_win, 0);
    SDL_ShowCursor(SDL_ENABLE);
    int hit = buttons.back().first;
    SDL_ShowMessageBox(&md, &hit);
    SDL_ShowCursor(g_cursorVisible ? SDL_ENABLE : SDL_DISABLE);
    return (uint32_t)hit;
}

// ------------------------------------------------------------------------------- audio
static SDL_AudioDeviceID g_dev = 0;
static MixFn g_mix = nullptr;
static std::thread g_fake;
static std::atomic<bool> g_fakeRun{false};

static void SDLCALL audioCb(void*, Uint8* stream, int len) {
    if (g_mix) g_mix((int16_t*)stream, len / 4);
    else memset(stream, 0, (size_t)len);
}

bool audioStart(int rate, MixFn mix) {
    audioStop();
    g_mix = mix;
    if (g_headless) {
        // consume audio in real time so end-of-sample callbacks still happen
        g_fakeRun = true;
        g_fake = std::thread([rate] {
            std::vector<int16_t> buf((size_t)rate / 50 * 2);
            FILE* dump = getenv("DUCK_WAVDUMP") ? fopen(getenv("DUCK_WAVDUMP"), "wb") : nullptr;  // raw s16 stereo
            while (g_fakeRun) {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                int frames = (int)(rate / 50 * g_speed);
                if ((int)buf.size() < frames * 2) buf.resize((size_t)frames * 2);
                g_mix(buf.data(), frames);
                if (dump) fwrite(buf.data(), 4, (size_t)frames, dump);
            }
            if (dump) fclose(dump);
        });
        return true;
    }
    if (!SDL_WasInit(SDL_INIT_AUDIO) && SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) return false;
    SDL_AudioSpec want{}, have{};
    want.freq = rate;
    want.format = AUDIO_S16SYS;
    want.channels = 2;
    want.samples = 1024;
    want.callback = audioCb;
    g_dev = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
    if (!g_dev) return false;
    SDL_PauseAudioDevice(g_dev, 0);
    return true;
}

void audioStop() {
    if (g_fakeRun) { g_fakeRun = false; if (g_fake.joinable()) g_fake.join(); }
    if (g_dev) { SDL_CloseAudioDevice(g_dev); g_dev = 0; }
    g_mix = nullptr;
}

}  // namespace host

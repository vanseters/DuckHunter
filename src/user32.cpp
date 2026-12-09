// USER32: windows, the message queue, timers, input state, strings.
#include <algorithm>
#include <cstdlib>
#include <deque>

#include "emu.h"
#include "host.h"
#include "user.h"

namespace emu {

Desktop g_desk;

struct WndClass {
    std::string name;
    uint32_t wndProc = 0, style = 0, hCursor = 0, hbr = 0;
};
static std::map<std::string, WndClass> g_classes;
static std::map<uint32_t, Window> g_windows;
static std::deque<Msg> g_queue;
struct Timer {
    uint32_t hwnd, id, ms, proc;
    uint64_t next;
    bool pending = false;
};
static std::vector<Timer> g_timers;
static uint8_t g_keys[256];       // GetKeyState: as of the last input message the game retrieved
static uint8_t g_asyncKeys[256];  // the physical state right now (bit 7 = down)
static int g_cursorCount = 0;
static uint32_t g_focus = 0, g_active = 0;
static bool g_quit = false;
static int g_exitCode = 0;
static uint32_t g_lastInputMs = 0;

Window* window(uint32_t hwnd) {
    auto it = g_windows.find(hwnd);
    return it == g_windows.end() ? nullptr : &it->second;
}
uint32_t topWindow() {
    for (auto& w : g_windows) if (!w.second.parent && w.second.visible) return w.first;
    return g_windows.empty() ? 0 : g_windows.begin()->first;
}

static uint64_t g_closeDeadline = 0;  // window closed by the user: force an exit if the game doesn't
std::function<void()> g_onClose;      // asks the game to exit the way its own Exit button does
std::function<void()> g_onForcedQuit; // last chance to save before a forced exit

bool quitRequested() { return g_quit; }
void requestQuit(int code) {
    g_quit = true;
    g_exitCode = code;
    cpu->halted = true;
}
int exitCode() { return g_exitCode; }

void postMessage(uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp) {
    Msg m{hwnd, msg, wp, lp, (uint32_t)nowMs(), (uint32_t)g_desk.cursorX, (uint32_t)g_desk.cursorY};
    // coalesce mouse moves
    if (msg == 0x200 && !g_queue.empty() && g_queue.back().msg == 0x200 && g_queue.back().hwnd == hwnd) {
        g_queue.back() = m;
        return;
    }
    g_queue.push_back(m);
}

uint32_t sendMessage(uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp) {
    Window* w = window(hwnd);
    if (!w || !w->wndProc) return 0;
    return cpu->call(w->wndProc, {hwnd, msg, wp, lp});
}

// PC/AT set-1 scan codes for the virtual keys the host produces (bit 8 = extended key).
static uint32_t scanCode(int vk) {
    static const char* row1 = "1234567890";
    static const uint8_t row1sc[] = {2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    static const char* letters = "QWERTYUIOPASDFGHJKLZXCVBNM";
    static const uint8_t lettersSc[] = {16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 30, 31, 32, 33, 34, 35, 36, 37, 38,
                                        44, 45, 46, 47, 48, 49, 50};
    for (int i = 0; i < 10; i++) if (vk == row1[i]) return row1sc[i];
    for (int i = 0; i < 26; i++) if (vk == letters[i]) return lettersSc[i];
    if (vk >= 0x70 && vk <= 0x79) return 0x3b + (uint32_t)(vk - 0x70);
    switch (vk) {
        case 0x08: return 0x0e; case 0x09: return 0x0f; case 0x0d: return 0x1c; case 0x10: return 0x2a;
        case 0x11: return 0x1d; case 0x12: return 0x38; case 0x13: return 0x45; case 0x14: return 0x3a;
        case 0x1b: return 0x01; case 0x20: return 0x39; case 0x7a: return 0x57; case 0x7b: return 0x58;
        case 0x21: return 0x149; case 0x22: return 0x151; case 0x23: return 0x14f; case 0x24: return 0x147;
        case 0x25: return 0x14b; case 0x26: return 0x148; case 0x27: return 0x14d; case 0x28: return 0x150;
        case 0x2d: return 0x152; case 0x2e: return 0x153;
        case 0x60: return 0x52; case 0x61: return 0x4f; case 0x62: return 0x50; case 0x63: return 0x51;
        case 0x64: return 0x4b; case 0x65: return 0x4c; case 0x66: return 0x4d; case 0x67: return 0x47;
        case 0x68: return 0x48; case 0x69: return 0x49; case 0x6a: return 0x37; case 0x6b: return 0x4e;
        case 0x6d: return 0x4a; case 0x6e: return 0x53; case 0x6f: return 0x135;
        case 0xba: return 0x27; case 0xbb: return 0x0d; case 0xbc: return 0x33; case 0xbd: return 0x0c;
        case 0xbe: return 0x34; case 0xbf: return 0x35; case 0xc0: return 0x29; case 0xdb: return 0x1a;
        case 0xdc: return 0x2b; case 0xdd: return 0x1b; case 0xde: return 0x28;
    }
    return 0;
}

// The character TranslateMessage produces for a key (US layout), with Shift and Caps Lock.
static int vkToChar(int vk) {
    bool shift = g_keys[0x10] & 0x80, caps = g_keys[0x14] & 1, ctrl = g_keys[0x11] & 0x80;
    if (vk >= 'A' && vk <= 'Z') {
        if (ctrl) return vk - 'A' + 1;
        return (shift != caps) ? vk : vk + 32;
    }
    if (ctrl) return 0;
    if (vk >= '0' && vk <= '9') return shift ? ")!@#$%^&*("[vk - '0'] : vk;
    if (vk >= 0x60 && vk <= 0x69) return '0' + (vk - 0x60);
    switch (vk) {
        case 0x08: case 0x09: case 0x0d: case 0x1b: case 0x20: return vk;
        case 0x6a: return '*'; case 0x6b: return '+'; case 0x6d: return '-'; case 0x6e: return '.'; case 0x6f: return '/';
        case 0xba: return shift ? ':' : ';'; case 0xbb: return shift ? '+' : '='; case 0xbc: return shift ? '<' : ',';
        case 0xbd: return shift ? '_' : '-'; case 0xbe: return shift ? '>' : '.'; case 0xbf: return shift ? '?' : '/';
        case 0xc0: return shift ? '~' : '`'; case 0xdb: return shift ? '{' : '['; case 0xdc: return shift ? '|' : '\\';
        case 0xdd: return shift ? '}' : ']'; case 0xde: return shift ? '"' : '\'';
    }
    return 0;
}

// WM_KEYDOWN/WM_SYSKEYDOWN -> WM_CHAR/WM_SYSCHAR at the front of the queue, where Windows puts it.
bool translateMessage(const Msg& k) {
    if (k.msg != 0x100 && k.msg != 0x104) return false;
    int ch = vkToChar((int)k.wp);
    if (!ch) return false;
    Msg m{k.hwnd, k.msg == 0x104 ? 0x106u : 0x102u, (uint32_t)ch, k.lp, (uint32_t)nowMs(), (uint32_t)g_desk.cursorX, (uint32_t)g_desk.cursorY};
    g_queue.push_front(m);
    return true;
}

static uint32_t mkParams(uint32_t keysMask, int x, int y) {
    (void)keysMask;
    return ((uint32_t)(uint16_t)y << 16) | (uint16_t)x;
}

static uint32_t mouseKeys() {
    uint32_t k = 0;
    if (g_asyncKeys[1] & 0x80) k |= 1;
    if (g_asyncKeys[2] & 0x80) k |= 2;
    if (g_asyncKeys[0x10] & 0x80) k |= 4;
    if (g_asyncKeys[0x11] & 0x80) k |= 8;
    return k;
}

// Windows updates the GetKeyState table as the thread reads input messages from its queue.
static void syncKeyState(const Msg& m) {
    switch (m.msg) {
        case 0x100: case 0x104: {
            uint8_t vk = (uint8_t)m.wp;
            bool wasDown = g_keys[vk] & 0x80;
            g_keys[vk] = (uint8_t)(0x80 | ((g_keys[vk] & 1) ^ (wasDown ? 0 : 1)));  // bit 0 toggles (Caps Lock)
            break;
        }
        case 0x101: case 0x105: g_keys[(uint8_t)m.wp] &= 1; break;
        case 0x201: case 0x203: g_keys[1] = 0x80; break;
        case 0x202: g_keys[1] = 0; break;
        case 0x204: case 0x206: g_keys[2] = 0x80; break;
        case 0x205: g_keys[2] = 0; break;
    }
}

// Converts one host event into window messages for the focused top-level window.
void hostEvent(const host::Event& e) {
    uint32_t hwnd = g_focus ? g_focus : topWindow();
    switch (e.type) {
        case host::Event::Quit:
            if (!g_closeDeadline && g_onClose) {
                g_onClose();
                g_closeDeadline = nowMs() + 3000;
            } else {
                if (g_onForcedQuit) g_onForcedQuit();
                requestQuit(0);
            }
            break;
        case host::Event::MouseMove:
            g_desk.cursorX = e.x;
            g_desk.cursorY = e.y;
            if (hwnd) postMessage(hwnd, 0x0200, mouseKeys(), mkParams(0, e.x, e.y));
            break;
        case host::Event::MouseDown:
        case host::Event::MouseUp: {
            bool down = e.type == host::Event::MouseDown;
            g_desk.cursorX = e.x;
            g_desk.cursorY = e.y;
            uint32_t msg = e.button == 1 ? (down ? 0x201 : 0x202) : (down ? 0x204 : 0x205);
            // CS_DBLCLKS windows get WM_xBUTTONDBLCLK for a second click within 500 ms and 2 pixels
            static uint64_t lastDown = 0;
            static int lastX = -100, lastY = -100, lastBtn = 0;
            if (down) {
                uint64_t now = nowMs();
                Window* w = window(hwnd);
                if (w && (w->classStyle & 8) && e.button == lastBtn && now - lastDown <= 500 &&
                    std::abs(e.x - lastX) <= 2 && std::abs(e.y - lastY) <= 2) {
                    msg += 2;
                    lastDown = 0;
                } else {
                    lastDown = now;
                    lastX = e.x;
                    lastY = e.y;
                    lastBtn = e.button;
                }
            }
            // wParam carries the button state as of this message
            uint32_t mk = g_asyncKeys[1] & 0x80 ? 1 : 0;
            if (g_asyncKeys[2] & 0x80) mk |= 2;
            g_asyncKeys[e.button == 1 ? 1 : 2] = down ? 0x80 : 0;
            mk = (mk & ~(e.button == 1 ? 1u : 2u)) | (down ? (e.button == 1 ? 1u : 2u) : 0u);
            if (g_asyncKeys[0x10] & 0x80) mk |= 4;
            if (g_asyncKeys[0x11] & 0x80) mk |= 8;
            if (hwnd) postMessage(hwnd, msg, mk, mkParams(0, e.x, e.y));
            g_lastInputMs = (uint32_t)nowMs();
            break;
        }
        case host::Event::KeyDown:
        case host::Event::KeyUp: {
            bool down = e.type == host::Event::KeyDown;
            uint8_t vk = (uint8_t)e.vk;
            g_asyncKeys[vk] = down ? 0x80 : 0;
            bool sys = e.alt || vk == 0x12;
            uint32_t msg = down ? (sys ? 0x104 : 0x100) : (sys ? 0x105 : 0x101);
            uint32_t sc = scanCode(vk);
            uint32_t lp = 1 | ((sc & 0xff) << 16) | ((sc & 0x100) << 16) | ((e.alt ? 1u : 0u) << 29) |
                          ((e.repeat || !down ? 1u : 0u) << 30) | ((down ? 0u : 1u) << 31);
            if (hwnd) postMessage(hwnd, msg, vk, lp);
            g_lastInputMs = (uint32_t)nowMs();
            break;
        }
        case host::Event::Text:
            break;  // characters come from TranslateMessage, as on Windows
        default:
            break;
    }
}

static void fireTimers() {
    uint64_t now = nowMs();
    for (auto& t : g_timers) {
        if (now >= t.next && !t.pending) {
            t.pending = true;
            t.next = now + std::max<uint32_t>(t.ms, 1);
            postMessage(t.hwnd, 0x0113, t.id, t.proc);
        }
    }
}

// Removes one message matching the filter, if any. Timers are generated lazily, like Windows.
bool takeMessage(Msg& out, uint32_t hwnd, uint32_t mn, uint32_t mx, bool remove) {
    fireTimers();
    for (auto it = g_queue.begin(); it != g_queue.end(); ++it) {
        if (hwnd && it->hwnd != hwnd) continue;
        if ((mn || mx) && (it->msg < mn || it->msg > mx)) continue;
        out = *it;
        if (remove) {
            syncKeyState(*it);
            if (it->msg == 0x0113)
                for (auto& t : g_timers) if (t.hwnd == it->hwnd && t.id == it->wp) t.pending = false;
            g_queue.erase(it);
        }
        return true;
    }
    return false;
}

static void writeMsg(uint32_t p, const Msg& m) {
    mem->wd(p, m.hwnd);
    mem->wd(p + 4, m.msg);
    mem->wd(p + 8, m.wp);
    mem->wd(p + 12, m.lp);
    mem->wd(p + 16, m.time);
    mem->wd(p + 20, m.x);
    mem->wd(p + 24, m.y);
}

uint32_t defWindowProc(uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp) {
    (void)wp; (void)lp;
    switch (msg) {
        case 0x0010:  // WM_CLOSE
            sendMessage(hwnd, 0x0002, 0, 0);  // WM_DESTROY
            requestQuit(0);
            return 0;
        case 0x0081: return 1;  // WM_NCCREATE
        case 0x0020: return 0;  // WM_SETCURSOR
        case 0x0014: return 1;  // WM_ERASEBKGND
        case 0x0112:            // WM_SYSCOMMAND
            if ((wp & 0xfff0) == 0xf060) postMessage(hwnd, 0x0010, 0, 0);
            return 0;
    }
    return 0;
}

// Builds the string for the guest's wsprintfA/printf-style calls. Args are read from guest memory.
std::string guestFormat(const std::string& fmt, uint32_t argp) {
    std::string out;
    for (size_t i = 0; i < fmt.size(); i++) {
        char ch = fmt[i];
        if (ch != '%') { out += ch; continue; }
        if (i + 1 < fmt.size() && fmt[i + 1] == '%') { out += '%'; i++; continue; }
        std::string spec = "%";
        size_t j = i + 1;
        while (j < fmt.size() && strchr("-+ #0", fmt[j])) spec += fmt[j++];
        while (j < fmt.size() && isdigit((unsigned char)fmt[j])) spec += fmt[j++];
        if (j < fmt.size() && fmt[j] == '.') { spec += fmt[j++]; while (j < fmt.size() && isdigit((unsigned char)fmt[j])) spec += fmt[j++]; }
        bool lng = false;
        while (j < fmt.size() && (fmt[j] == 'l' || fmt[j] == 'h')) { lng = true; j++; }
        (void)lng;
        if (j >= fmt.size()) break;
        char conv = fmt[j];
        char buf[512];
        switch (conv) {
            case 's': {
                uint32_t p = mem->rd(argp); argp += 4;
                std::string s = p ? mem->str(p) : "(null)";
                snprintf(buf, sizeof buf, (spec + "s").c_str(), s.c_str());
                out += buf;
                break;
            }
            case 'c': { char cc = (char)mem->rd(argp); argp += 4; out += cc; break; }
            case 'd': case 'i': case 'u': case 'x': case 'X': case 'o': {
                uint32_t v = mem->rd(argp); argp += 4;
                if (conv == 'd' || conv == 'i') snprintf(buf, sizeof buf, (spec + "d").c_str(), (int)v);
                else snprintf(buf, sizeof buf, (spec + conv).c_str(), v);
                out += buf;
                break;
            }
            case 'f': case 'g': case 'e': {
                double d;
                uint64_t u = mem->rd(argp) | ((uint64_t)mem->rd(argp + 4) << 32);
                memcpy(&d, &u, 8);
                argp += 8;
                snprintf(buf, sizeof buf, (spec + conv).c_str(), d);
                out += buf;
                break;
            }
            case 'p': { uint32_t v = mem->rd(argp); argp += 4; snprintf(buf, sizeof buf, "%08X", v); out += buf; break; }
            default: out += spec + conv; break;
        }
        i = j;
    }
    return out;
}

static std::string loadString(uint32_t id) {
    uint32_t size = 0;
    uint32_t p = findResource(6, id / 16 + 1, &size);
    if (!p) return "";
    for (uint32_t k = 0; k < (id & 15); k++) p += 2 + 2 * mem->rw(p);
    uint32_t n = mem->rw(p);
    std::string s;
    for (uint32_t k = 0; k < n; k++) s += (char)mem->rw(p + 2 + 2 * k);
    return s;
}

// Host events and display only; safe to call between any two guest instructions.
void pumpHost() {
    host::Event e;
    while (host::poll(e)) hostEvent(e);
    if (g_closeDeadline && nowMs() > g_closeDeadline && !g_quit) {
        if (g_onForcedQuit) g_onForcedQuit();
        requestQuit(0);
    }
    presentIfDirty();
}

// Also runs guest callbacks (sound end-of-sample), so only call from inside an API function.
void pump() {
    pumpHost();
    pumpAudio();
}

void registerUser32() {
    const std::string U = "USER32.dll";
    memset(g_keys, 0, sizeof g_keys);
    memset(g_asyncKeys, 0, sizeof g_asyncKeys);
    g_desk.cursorX = 320;
    g_desk.cursorY = 240;

    defineApi(U, "RegisterClassA", 1, [](Call& c) -> uint32_t {
        uint32_t wc = c.a(0);
        WndClass k;
        k.style = mem->rd(wc);
        k.wndProc = mem->rd(wc + 4);
        k.hCursor = mem->rd(wc + 24);
        k.hbr = mem->rd(wc + 28);
        uint32_t np = mem->rd(wc + 36);
        k.name = np < 0x10000 ? "#" + std::to_string(np) : dos_upper(mem->str(np));
        g_classes[k.name] = k;
        return 0xc000 + (uint32_t)g_classes.size();
    });
    defineApi(U, "CreateWindowExA", 12, [](Call& c) -> uint32_t {
        std::string cls = c.a(1) < 0x10000 ? "#" + std::to_string(c.a(1)) : dos_upper(c.s(1));
        auto it = g_classes.find(cls);
        if (it == g_classes.end()) { log("CreateWindowExA: unknown class %s", cls.c_str()); return 0; }
        static uint32_t next = 0x00010010;
        uint32_t hwnd = next;
        next += 0x10;
        Window w;
        w.hwnd = hwnd;
        w.cls = cls;
        w.title = c.s(2);
        w.style = c.a(3);
        w.exStyle = c.a(0);
        int32_t x = c.i(4), y = c.i(5), wd = c.i(6), ht = c.i(7);
        if (x == (int32_t)0x80000000) x = 0;
        if (y == (int32_t)0x80000000) y = 0;
        if (wd == (int32_t)0x80000000) wd = g_desk.width;
        if (ht == (int32_t)0x80000000) ht = g_desk.height;
        w.x = x; w.y = y; w.w = wd; w.h = ht;
        w.parent = c.a(8);
        w.wndProc = it->second.wndProc;
        w.classStyle = it->second.style;
        w.visible = (w.style & 0x10000000u) != 0;
        g_windows[hwnd] = w;
        log("CreateWindowExA(%s, \"%s\", %08x, %d,%d %dx%d) -> %x", cls.c_str(), w.title.c_str(), w.style, x, y, wd, ht, hwnd);
        // CREATESTRUCT
        uint32_t cs = alloc(48);
        mem->wd(cs + 0, c.a(11));
        mem->wd(cs + 4, c.a(10));
        mem->wd(cs + 8, c.a(9));
        mem->wd(cs + 12, c.a(8));
        mem->wd(cs + 16, (uint32_t)ht);
        mem->wd(cs + 20, (uint32_t)wd);
        mem->wd(cs + 24, (uint32_t)y);
        mem->wd(cs + 28, (uint32_t)x);
        mem->wd(cs + 32, c.a(3));
        mem->wd(cs + 36, c.a(2));
        mem->wd(cs + 40, c.a(1));
        mem->wd(cs + 44, c.a(0));
        if (!sendMessage(hwnd, 0x0081, 0, cs)) { g_windows.erase(hwnd); free(cs); return 0; }
        if ((int32_t)sendMessage(hwnd, 0x0001, 0, cs) == -1) { g_windows.erase(hwnd); free(cs); return 0; }
        free(cs);
        if (!w.parent && !g_focus) g_focus = hwnd;
        if (w.visible) {
            g_active = hwnd;
            sendMessage(hwnd, 0x001c, 1, 0);       // WM_ACTIVATEAPP
            sendMessage(hwnd, 0x0006, 1, 0);       // WM_ACTIVATE
            sendMessage(hwnd, 0x0007, 0, 0);       // WM_SETFOCUS
        }
        return hwnd;
    });
    defineApi(U, "DestroyWindow", 1, [](Call& c) -> uint32_t {
        uint32_t h = c.a(0);
        if (!window(h)) return 0;
        sendMessage(h, 0x0002, 0, 0);
        sendMessage(h, 0x0082, 0, 0);
        g_windows.erase(h);
        for (auto it = g_timers.begin(); it != g_timers.end();) it = it->hwnd == h ? g_timers.erase(it) : it + 1;
        if (g_focus == h) g_focus = 0;
        if (g_active == h) g_active = 0;
        return 1;
    });
    defineApi(U, "ShowWindow", 2, [](Call& c) -> uint32_t {
        Window* w = window(c.a(0));
        if (!w) return 0;
        bool was = w->visible;
        w->visible = c.a(1) != 0;
        if (!was && w->visible && !w->parent) {
            g_active = g_focus = w->hwnd;
            sendMessage(w->hwnd, 0x001c, 1, 0);
            sendMessage(w->hwnd, 0x0006, 1, 0);
            sendMessage(w->hwnd, 0x0007, 0, 0);
        }
        return was ? 1 : 0;
    });
    defineApi(U, "EnableWindow", 2, [](Call&) -> uint32_t { return 0; });
    defineApi(U, "SetFocus", 1, [](Call& c) -> uint32_t { uint32_t o = g_focus; if (window(c.a(0))) g_focus = c.a(0); return o; });
    defineApi(U, "SetActiveWindow", 1, [](Call& c) -> uint32_t { uint32_t o = g_active; if (window(c.a(0))) g_active = c.a(0); return o; });
    defineApi(U, "SetForegroundWindow", 1, [](Call& c) -> uint32_t { if (window(c.a(0))) g_active = g_focus = c.a(0); return 1; });
    defineApi(U, "GetActiveWindow", 0, [](Call&) -> uint32_t { return g_active; });
    defineApi(U, "GetLastActivePopup", 1, [](Call& c) -> uint32_t { return c.a(0); });
    defineApi(U, "SetWindowPos", 7, [](Call& c) -> uint32_t {
        Window* w = window(c.a(0));
        if (!w) return 0;
        uint32_t fl = c.a(6);
        if (!(fl & 2)) { w->x = c.i(2); w->y = c.i(3); }
        if (!(fl & 1)) { w->w = c.i(4); w->h = c.i(5); }
        if (fl & 0x40) w->visible = true;
        if (fl & 0x80) w->visible = false;
        return 1;
    });
    defineApi(U, "GetClientRect", 2, [](Call& c) -> uint32_t {
        Window* w = window(c.a(0));
        int wd = w ? w->w : g_desk.width, ht = w ? w->h : g_desk.height;
        mem->wd(c.a(1), 0);
        mem->wd(c.a(1) + 4, 0);
        mem->wd(c.a(1) + 8, (uint32_t)wd);
        mem->wd(c.a(1) + 12, (uint32_t)ht);
        return 1;
    });
    defineApi(U, "DefWindowProcA", 4, [](Call& c) -> uint32_t { return defWindowProc(c.a(0), c.a(1), c.a(2), c.a(3)); });

    // ---------------------------------------------------------------- messages
    defineApi(U, "PeekMessageA", 5, [](Call& c) -> uint32_t {
        static uint64_t lastPump = 0;
        static uint32_t emptyPolls = 0;
        uint64_t now = nowMs();
        if (now != lastPump) { pump(); lastPump = now; }
        Msg m;
        if (takeMessage(m, c.a(1), c.a(2), c.a(3), c.a(4) & 1)) {
            writeMsg(c.a(0), m);
            emptyPolls = 0;
            return 1;
        }
        // A game loop polling an empty queue: give the host a moment so we don't spin a core.
        if (++emptyPolls > 64) { host::wait(1); pump(); emptyPolls = 0; }
        return 0;
    });
    defineApi(U, "WaitMessage", 0, [](Call&) -> uint32_t {
        for (int i = 0; i < 1000 && !g_quit; i++) {
            pump();
            fireTimers();
            if (!g_queue.empty()) break;
            host::wait(2);
        }
        return 1;
    });
    defineApi(U, "TranslateMessage", 1, [](Call& c) -> uint32_t {
        Msg m{mem->rd(c.a(0)), mem->rd(c.a(0) + 4), mem->rd(c.a(0) + 8), mem->rd(c.a(0) + 12), 0, 0, 0};
        return translateMessage(m) ? 1 : 0;
    });
    defineApi(U, "DispatchMessageA", 1, [](Call& c) -> uint32_t {
        uint32_t p = c.a(0);
        uint32_t hwnd = mem->rd(p), msg = mem->rd(p + 4), wp = mem->rd(p + 8), lp = mem->rd(p + 12);
        if (msg == 0x0113 && lp) return cpu->call(lp, {hwnd, msg, wp, (uint32_t)nowMs()});
        Window* w = window(hwnd);
        if (!w) return 0;
        return cpu->call(w->wndProc, {hwnd, msg, wp, lp});
    });
    defineApi(U, "SetTimer", 4, [](Call& c) -> uint32_t {
        uint32_t id = c.a(1);
        for (auto& t : g_timers) if (t.hwnd == c.a(0) && t.id == id) { t.ms = c.a(2); t.proc = c.a(3); t.next = nowMs() + t.ms; return id; }
        g_timers.push_back({c.a(0), id, c.a(2), c.a(3), nowMs() + c.a(2)});
        return id;
    });
    defineApi(U, "KillTimer", 2, [](Call& c) -> uint32_t {
        for (auto it = g_timers.begin(); it != g_timers.end(); ++it)
            if (it->hwnd == c.a(0) && it->id == c.a(1)) { g_timers.erase(it); return 1; }
        return 0;
    });

    // ---------------------------------------------------------------- input
    defineApi(U, "GetKeyState", 1, [](Call& c) -> uint32_t {
        uint8_t k = g_keys[c.a(0) & 0xff];
        return (k & 0x80 ? 0xff80u : 0) | (k & 1);
    });
    defineApi(U, "GetCursorPos", 1, [](Call& c) -> uint32_t {
        mem->wd(c.a(0), (uint32_t)g_desk.cursorX);
        mem->wd(c.a(0) + 4, (uint32_t)g_desk.cursorY);
        return 1;
    });
    defineApi(U, "SetCursorPos", 2, [](Call& c) -> uint32_t {
        g_desk.cursorX = std::max(0, std::min(g_desk.width - 1, c.i(0)));
        g_desk.cursorY = std::max(0, std::min(g_desk.height - 1, c.i(1)));
        return 1;
    });
    defineApi(U, "ShowCursor", 1, [](Call& c) -> uint32_t {
        g_cursorCount += c.a(0) ? 1 : -1;
        return (uint32_t)g_cursorCount;
    });
    defineApi(U, "SetCursor", 1, [](Call&) -> uint32_t { return 0; });
    defineApi(U, "LoadCursorA", 2, [](Call& c) -> uint32_t { return 0x00020000 | (c.a(1) & 0xffff); });
    defineApi(U, "LoadIconA", 2, [](Call& c) -> uint32_t { return 0x00030000 | (c.a(1) & 0xffff); });

    // ---------------------------------------------------------------- misc
    defineApi(U, "LoadStringA", 4, [](Call& c) -> uint32_t {
        std::string s = loadString(c.a(1));
        uint32_t n = c.a(3);
        if (!n) return 0;
        s = s.substr(0, n - 1);
        mem->wstr(c.a(2), s);
        return (uint32_t)s.size();
    });
    defineApi(U, "MessageBoxA", 4, [](Call& c) -> uint32_t {
        std::string text = c.s(1), cap = c.s(2);
        uint32_t type = c.a(3);
        log("MessageBox [%s] %s (type %x)", cap.c_str(), text.c_str(), type);
        return host::messageBox(cap, text, type & 0xf);
    });
    defineApi(U, "wsprintfA", -1, [](Call& c) -> uint32_t {
        std::string s = guestFormat(c.s(1), c.c.r[cpu::ESP] + 12);
        mem->wstr(c.a(0), s);
        return (uint32_t)s.size();
    });
    defineApi(U, "GetDC", 1, [](Call& c) -> uint32_t { return windowDC(c.a(0)); });
    defineApi(U, "ReleaseDC", 2, [](Call&) -> uint32_t { return 1; });
    defineApi(U, "GetSystemMetrics", 1, [](Call& c) -> uint32_t {
        switch (c.a(0)) {
            case 0: return (uint32_t)g_desk.width;
            case 1: return (uint32_t)g_desk.height;
        }
        return 0;
    });
}

}  // namespace emu

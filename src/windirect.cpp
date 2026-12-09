// SciTech WinDirect 6.2 (WDIR62F.DLL) and PM/Pro (PMPRO62F.DLL), as used by MGL 3 on its DirectDraw path.
// WinDirect provides MGL's fullscreen window and event queue; this is a native reimplementation of the
// shipped DLL's behaviour (36-byte event records, a 100-entry queue, mouse-move coalescing, positions
// scaled from desktop to mode coordinates). The 16-bit GDI shutdown it performs is not needed here.
#include <algorithm>
#include <deque>

#include "emu.h"
#include "host.h"
#include "user.h"

namespace emu {

bool takeMessage(Msg& out, uint32_t hwnd, uint32_t mn, uint32_t mx, bool remove);
uint32_t defWindowProc(uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp);

enum : uint32_t {
    EVT_KEYDOWN = 1, EVT_KEYREPEAT = 2, EVT_KEYUP = 4, EVT_MOUSEDOWN = 8, EVT_MOUSEUP = 0x10,
    EVT_MOUSEMOVE = 0x20, EVT_TIMERTICK = 0x40,
};

struct Event {
    uint32_t which = 0, what = 0, when = 0;
    int32_t x = 0, y = 0;
    uint32_t message = 0, modifiers = 0;
};
static std::deque<Event> g_events;
static int g_lastMove = -1;          // index of the queued mouse-move event that later moves update
static int g_mouseX = 0, g_mouseY = 0;
static uint32_t g_mouseCb = 0, g_eventProc = 0, g_suspendCb = 0, g_appInst = 0;
static uint32_t g_mainHwnd = 0, g_fsHwnd = 0, g_ticks = 0;
static bool g_fullscreen = false, g_classDone = false;
static int g_deskW = 640, g_deskH = 480, g_modeW = 640, g_modeH = 480;

static void queueEvent(const Event& e) {
    if (g_events.size() >= 100) return;
    g_events.push_back(e);
}

// Converts pending window messages into events (WDIR62F's internal pump), then dispatches them.
static void pumpEvents() {
    pump();
    Msg m;
    while (takeMessage(m, 0, 0, 0, true)) {
        Event e;
        switch (m.msg) {
            case 0x201: e.what = EVT_MOUSEDOWN; e.message = 1; break;
            case 0x202: e.what = EVT_MOUSEUP; e.message = 1; break;
            case 0x203: e.what = EVT_MOUSEDOWN; e.message = 1; e.modifiers = 0x8000; break;  // double click
            case 0x204: e.what = EVT_MOUSEDOWN; e.message = 4; break;
            case 0x205: e.what = EVT_MOUSEUP; e.message = 4; break;
            case 0x206: e.what = EVT_MOUSEDOWN; e.message = 4; e.modifiers = 0x8000; break;
            case 0x200: e.what = EVT_MOUSEMOVE; break;
            case 0x100: case 0x104: e.what = ((m.lp >> 16) & 0x4000) ? EVT_KEYREPEAT : EVT_KEYDOWN; break;
            case 0x101: case 0x105: e.what = EVT_KEYUP; break;
            case 0x113: e.what = EVT_TIMERTICK; break;
        }
        bool skip = false;
        if (e.what & (EVT_MOUSEDOWN | EVT_MOUSEUP | EVT_MOUSEMOVE)) {
            e.x = (int32_t)((int64_t)(int32_t)m.x * g_modeW / g_deskW);
            e.y = (int32_t)((int64_t)(int32_t)m.y * g_modeH / g_deskH);
            if (e.what == EVT_MOUSEMOVE) {
                if (e.x != g_mouseX || e.y != g_mouseY) {
                    g_mouseX = e.x;
                    g_mouseY = e.y;
                    if (g_mouseCb) cpu->call(g_mouseCb, {(uint32_t)e.x, (uint32_t)e.y});
                }
                if (g_lastMove >= 0 && g_lastMove < (int)g_events.size()) {
                    g_events[(size_t)g_lastMove].x = g_mouseX;
                    g_events[(size_t)g_lastMove].y = g_mouseY;
                    skip = true;
                } else g_lastMove = (int)g_events.size();
            } else g_lastMove = -1;
            if (m.wp & 1) e.modifiers |= 1;
            if (m.wp & 2) e.modifiers |= 2;
            if (m.wp & 4) e.modifiers |= 0x18;
            if (m.wp & 8) e.modifiers |= 0x20;
        }
        if (!skip && (e.what & (EVT_KEYDOWN | EVT_KEYREPEAT | EVT_KEYUP))) {
            // TranslateMessage, then pick up the character it produced
            translateMessage(m);
            Msg ch;
            if (takeMessage(ch, 0, 0x102, 0x102, true)) e.message = ch.wp & 0xff;
            if (takeMessage(ch, 0, 0x106, 0x106, true)) e.message = ch.wp & 0xff;
            e.message |= (m.lp >> 8) & 0xff00;  // scan code
            if (e.what == EVT_KEYREPEAT) e.message |= m.lp << 16;
            if ((m.lp >> 16) & 0x2000) e.modifiers |= 0x40;
            uint32_t ks = cpu->call(apiAddress("user32.dll", "GetKeyState"), {0x10});
            if (ks & 0x8000) e.modifiers |= 0x18;
            ks = cpu->call(apiAddress("user32.dll", "GetKeyState"), {0x11});
            if (ks & 0x8000) e.modifiers |= 0x20;
            g_lastMove = -1;
        }
        if (!skip && e.what) {
            e.when = m.time;
            queueEvent(e);
        }
        // DispatchMessage
        if (Window* w = window(m.hwnd)) {
            if (m.msg == 0x113 && m.lp) cpu->call(m.lp, {m.hwnd, m.msg, m.wp, m.time});
            else if (w->wndProc) cpu->call(w->wndProc, {m.hwnd, m.msg, m.wp, m.lp});
        }
    }
}

static void writeEvent(uint32_t p, const Event& e) {
    mem->wd(p + 0, e.which);
    mem->wd(p + 4, e.what);
    mem->wd(p + 8, e.when);
    mem->wd(p + 12, (uint32_t)e.x);
    mem->wd(p + 16, (uint32_t)e.y);
    mem->wd(p + 20, e.message);
    mem->wd(p + 24, e.modifiers);
    mem->wd(p + 28, 0xffffffffu);
    mem->wd(p + 32, 0xffffffffu);
}

static bool getEvent(uint32_t evt, uint32_t mask, bool remove) {
    pumpEvents();
    mem->wd(evt + 4, 0);
    for (size_t i = 0; i < g_events.size(); i++) {
        if (!(g_events[i].what & mask)) continue;
        writeEvent(evt, g_events[i]);
        if (remove) {
            if ((int)i == g_lastMove) g_lastMove = -1;
            else if ((int)i < g_lastMove) g_lastMove--;
            g_events.erase(g_events.begin() + (long)i);
        }
        return true;
    }
    return false;
}

static uint32_t g_winProcThunk = 0;

void registerWinDirect() {
    const std::string W = "wdir62f.dll";
    g_winProcThunk = defineThunk("WD_winProc", 4, [](Call& c) -> uint32_t {
        uint32_t hwnd = c.a(0), msg = c.a(1), wp = c.a(2), lp = c.a(3);
        if (msg == 0x400) return 0;  // WM_USER: WinDirect's Alt-Tab suspend (windowed here, so nothing to do)
        if (g_eventProc) return cpu->call(g_eventProc, {hwnd, msg, wp, lp});
        if (msg == 6) return 0;
        return defWindowProc(hwnd, msg, wp, lp);
    });
    defineApi(W, "WD_winProc", 4, [](Call& c) -> uint32_t { return cpu->call(g_winProcThunk, {c.a(0), c.a(1), c.a(2), c.a(3)}); });
    defineApi(W, "_WD_startFullScreen", -1, [](Call& c) -> uint32_t {
        g_deskW = g_desk.width;
        g_deskH = g_desk.height;
        g_modeW = (int)c.a(1);
        g_modeH = (int)c.a(2);
        log("WD_startFullScreen(%x, %d, %d)", c.a(0), g_modeW, g_modeH);
        if (g_fullscreen) return g_fsHwnd;
        g_mainHwnd = c.a(0);
        if (g_mainHwnd) {
            if (Window* w = window(g_mainHwnd)) w->visible = false;
        }
        g_events.clear();
        g_lastMove = -1;
        if (!g_classDone) {
            uint32_t wc = alloc(40);
            uint32_t name = allocString("WinDirect32Window");
            mem->wd(wc + 0, 8);
            mem->wd(wc + 4, g_winProcThunk);
            mem->wd(wc + 36, name);
            cpu->call(apiAddress("user32.dll", "RegisterClassA"), {wc});
            g_classDone = true;
        }
        uint32_t title = allocString("WinDirect Fullscreen Application");
        uint32_t cls = allocString("WinDirect32Window");
        g_fsHwnd = cpu->call(apiAddress("user32.dll", "CreateWindowExA"),
                             {0, cls, title, 0x81000000u, 0, 0, (uint32_t)g_deskW, (uint32_t)g_deskH, 0, 0, g_appInst, 0});
        cpu->call(apiAddress("user32.dll", "ShowWindow"), {g_fsHwnd, 5});
        cpu->call(apiAddress("user32.dll", "SetFocus"), {g_fsHwnd});
        cpu->call(apiAddress("user32.dll", "SetForegroundWindow"), {g_fsHwnd});
        g_fullscreen = true;
        return g_fsHwnd;
    });
    defineApi(W, "_WD_restoreGDI", -1, [](Call&) -> uint32_t {
        if (!g_fullscreen) return 0;
        g_fullscreen = false;
        log("WD_restoreGDI");
        if (g_fsHwnd) cpu->call(apiAddress("user32.dll", "DestroyWindow"), {g_fsHwnd});
        g_fsHwnd = 0;
        if (g_mainHwnd) {
            cpu->call(apiAddress("user32.dll", "ShowWindow"), {g_mainHwnd, 5});
            cpu->call(apiAddress("user32.dll", "SetFocus"), {g_mainHwnd});
        }
        return 0;
    });
    defineApi(W, "_WD_inFullScreen", -1, [](Call&) -> uint32_t { return g_fullscreen ? 1 : 0; });
    defineApi(W, "_WD_isSafeMode", -1, [](Call&) -> uint32_t { return 0; });
    defineApi(W, "_WD_setAppInstance", -1, [](Call& c) -> uint32_t { g_appInst = c.a(0); return 0; });
    defineApi(W, "_WD_registerEventProc", -1, [](Call& c) -> uint32_t { g_eventProc = c.a(0); return 0; });
    defineApi(W, "_WD_setSuspendAppCallback", -1, [](Call& c) -> uint32_t { g_suspendCb = c.a(0); return 0; });
    defineApi(W, "__WD_doSuspendApp", -1, [](Call&) -> uint32_t { return 0; });
    defineApi(W, "_WD_setMouseCallback", -1, [](Call& c) -> uint32_t { g_mouseCb = c.a(0); return 0; });
    defineApi(W, "_WD_getMousePos", -1, [](Call& c) -> uint32_t {
        mem->wd(c.a(0), (uint32_t)g_mouseX);
        mem->wd(c.a(1), (uint32_t)g_mouseY);
        return 0;
    });
    defineApi(W, "_WD_setMousePos", -1, [](Call& c) -> uint32_t {
        g_mouseX = c.i(0);
        g_mouseY = c.i(1);
        if (g_mouseCb) cpu->call(g_mouseCb, {c.a(0), c.a(1)});
        g_desk.cursorX = (int)((int64_t)g_mouseX * g_deskW / std::max(1, g_modeW));
        g_desk.cursorY = (int)((int64_t)g_mouseY * g_deskH / std::max(1, g_modeH));
        return (uint32_t)c.i(1);
    });
    defineApi(W, "_WD_setTimerTick", -1, [](Call& c) -> uint32_t {
        uint32_t old = g_ticks;
        cpu->call(apiAddress("user32.dll", "KillTimer"), {g_fsHwnd, 1});
        g_ticks = c.a(0);
        if (g_ticks) cpu->call(apiAddress("user32.dll", "SetTimer"), {g_fsHwnd, 1, (uint32_t)(g_ticks * 54.925), 0});
        return old;
    });
    defineApi(W, "_WD_getEvent", -1, [](Call& c) -> uint32_t { return getEvent(c.a(0), c.a(1), true) ? 1 : 0; });
    defineApi(W, "_WD_peekEvent", -1, [](Call& c) -> uint32_t { return getEvent(c.a(0), c.a(1), false) ? 1 : 0; });
    defineApi(W, "_WD_postEvent", -1, [](Call& c) -> uint32_t {
        if (g_events.size() >= 100) return 0;
        Event e;
        e.which = c.a(0);
        e.what = c.a(1);
        e.when = (uint32_t)nowMs();
        e.message = c.a(2);
        e.modifiers = c.a(3);
        queueEvent(e);
        return 1;
    });
    defineApi(W, "_WD_flushEvent", -1, [](Call& c) -> uint32_t {
        uint32_t tmp = alloc(36);
        while (getEvent(tmp, c.a(0), true)) {}
        free(tmp);
        return 0;
    });
    defineApi(W, "_WD_haltEvent", -1, [](Call& c) -> uint32_t {
        for (;;) {
            if (getEvent(c.a(0), 0xffff, true) && (mem->rd(c.a(0) + 4) & c.a(1))) break;
            if (quitRequested() || !cpu->fault.empty()) break;
            host::wait(2);
        }
        return 0;
    });
    defineApi(W, "_WD_messageBox", -1, [](Call& c) -> uint32_t {
        return cpu->call(apiAddress("user32.dll", "MessageBoxA"), {g_fsHwnd, c.a(0), c.a(1), c.a(2)});
    });

    // PM/Pro: real-mode memory and selectors. A 1 MB guest block stands in for the first megabyte of the PC
    // (BIOS data area, VGA memory); real-mode interrupts are not available, so MGL's VESA BIOS probe fails
    // and it uses DirectDraw, as it would on a Windows 95 PC without a VBE 2.0 card.
    static uint32_t lowmem = 0, nextSel = 0x40, nextRealSeg = 0x9000;
    auto low = [] {
        if (!lowmem) {
            lowmem = alloc(0x100000);
            mem->wb(lowmem + 0x449, 3);     // BIOS video mode: 80x25 colour text
            mem->ww(lowmem + 0x44a, 80);
        }
        return lowmem;
    };
    auto newSel = [](uint32_t base) -> uint32_t {
        uint32_t sel = (nextSel << 3) | 7;
        cpu->selBase[nextSel++] = base;
        return sel;
    };
    auto selAddr = [](uint32_t sel, uint32_t off) { return cpu->selBase[(sel & 0xffff) >> 3] + off; };
    const std::string P = "pmpro62f.dll";
    defineApi(P, "_PM_getModeType", -1, [](Call&) -> uint32_t { return 2; });  // 32-bit protected mode
    defineApi(P, "_PM_getBIOSSelector", -1, [low, newSel](Call&) -> uint32_t {
        static uint32_t s = 0;
        if (!s) s = newSel(low() + 0x400);
        return s;
    });
    auto physSel = [low, newSel](uint32_t phys) -> uint32_t { return phys < 0x100000 ? newSel(low() + phys) : 0; };
    defineApi(P, "_PM_getVGASelector", -1, [physSel](Call&) -> uint32_t { return physSel(0xa0000); });
    defineApi(P, "_PM_getVGAGraphSelector", -1, [physSel](Call&) -> uint32_t { return physSel(0xa0000); });
    defineApi(P, "_PM_getVGAColorTextSelector", -1, [physSel](Call&) -> uint32_t { return physSel(0xb8000); });
    defineApi(P, "_PM_getVGAMonoTextSelector", -1, [physSel](Call&) -> uint32_t { return physSel(0xb0000); });
    defineApi(P, "_PM_createSelector", -1, [physSel](Call& c) -> uint32_t {
        uint32_t s = physSel(c.a(0));
        if (!s) log("PM/Pro: PM_createSelector(%08x) for memory above 1 MB refused", c.a(0));
        return s;
    });
    defineApi(P, "_PM_freeSelector", -1, [](Call&) -> uint32_t { return 0; });
    defineApi(P, "_PM_mapPhysicalAddr", -1, [low](Call& c) -> uint32_t {
        if (c.a(0) < 0x100000) return low() + c.a(0);
        log("PM/Pro: PM_mapPhysicalAddr(%08x) refused", c.a(0));
        return 0;
    });
    defineApi(P, "_PM_allocRealSeg", -1, [low, newSel](Call& c) -> uint32_t {
        uint32_t size = (c.a(0) + 15) & ~15u;
        uint32_t seg = nextRealSeg;
        nextRealSeg += size >> 4;
        uint32_t sel = newSel(low() + seg * 16);
        mem->wd(c.a(1), sel);
        mem->wd(c.a(2), 0);
        mem->wd(c.a(3), seg);
        mem->wd(c.a(4), 0);
        return 1;
    });
    defineApi(P, "_PM_freeRealSeg", -1, [](Call&) -> uint32_t { return 0; });
    defineApi(P, "_PM_mapRealPointer", -1, [newSel, low](Call& c) -> uint32_t {
        // (uint *sel, uint *off, uint r_seg, uint r_off)
        mem->wd(c.a(0), newSel(low() + c.a(2) * 16));
        mem->wd(c.a(1), c.a(3));
        return 0;
    });
    defineApi(P, "_PM_getByte", -1, [selAddr](Call& c) -> uint32_t { return mem->rb(selAddr(c.a(0), c.a(1))); });
    defineApi(P, "_PM_getWord", -1, [selAddr](Call& c) -> uint32_t { return mem->rw(selAddr(c.a(0), c.a(1))); });
    defineApi(P, "_PM_getLong", -1, [selAddr](Call& c) -> uint32_t { return mem->rd(selAddr(c.a(0), c.a(1))); });
    defineApi(P, "_PM_setByte", -1, [selAddr](Call& c) -> uint32_t { mem->wb(selAddr(c.a(0), c.a(1)), (uint8_t)c.a(2)); return 0; });
    defineApi(P, "_PM_setWord", -1, [selAddr](Call& c) -> uint32_t { mem->ww(selAddr(c.a(0), c.a(1)), (uint16_t)c.a(2)); return 0; });
    defineApi(P, "_PM_setLong", -1, [selAddr](Call& c) -> uint32_t { mem->wd(selAddr(c.a(0), c.a(1)), c.a(2)); return 0; });
    defineApi(P, "_PM_memcpynf", -1, [selAddr](Call& c) -> uint32_t {  // (dst, srcSel, srcOff, n)
        for (uint32_t i = 0; i < c.a(3); i++) mem->wb(c.a(0) + i, mem->rb(selAddr(c.a(1), c.a(2)) + i));
        return 0;
    });
    defineApi(P, "_PM_memcpyfn", -1, [selAddr](Call& c) -> uint32_t {  // (dstSel, dstOff, src, n)
        for (uint32_t i = 0; i < c.a(3); i++) mem->wb(selAddr(c.a(0), c.a(1)) + i, mem->rb(c.a(2) + i));
        return 0;
    });
    defineApi(P, "_PM_saveDS", -1, [](Call&) -> uint32_t { return 0x23; });
    defineApi(P, "_PM_loadDS", -1, [](Call&) -> uint32_t { return 0; });
    auto int86 = [](Call& c, int inArg, int outArg) -> uint32_t {
        // RMREGS: eax ebx ecx edx esi edi cflag. Report failure (carry set, AX unchanged).
        uint32_t in = c.a(inArg), out = c.a(outArg);
        log("PM/Pro: real-mode INT %02X AX=%04X (no BIOS here)", c.a(0), mem->rd(in) & 0xffff);
        if (out != in) for (int i = 0; i < 7; i++) mem->wd(out + 4 * i, mem->rd(in + 4 * i));
        mem->wd(out + 24, 1);
        return mem->rd(out) & 0xffff;
    };
    defineApi(P, "_PM_int86", -1, [int86](Call& c) -> uint32_t { return int86(c, 1, 2); });
    defineApi(P, "_PM_int86x", -1, [int86](Call& c) -> uint32_t { return int86(c, 1, 2); });
    defineApi(P, "_PM_int386", -1, [int86](Call& c) -> uint32_t { return int86(c, 1, 2); });
    defineApi(P, "_PM_int386x", -1, [int86](Call& c) -> uint32_t { return int86(c, 1, 2); });
    defineApi(P, "_PM_callRealMode", -1, [](Call&) -> uint32_t { log("PM/Pro: PM_callRealMode (no BIOS here)"); return 0; });
    defineApi(P, "_PM_availableMemory", -1, [](Call& c) -> uint32_t {
        mem->wd(c.a(0), 64u << 20);
        mem->wd(c.a(1), 64u << 20);
        return 0;
    });
    defineApi(P, "_PM_segread", -1, [](Call& c) -> uint32_t {
        for (int i = 0; i < 6; i++) mem->ww(c.a(0) + 2 * (uint32_t)i, cpu->s[i].sel);
        return 0;
    });
    for (const char* n : {"_PM_setBankA", "_PM_setBankAB", "_PM_setCRTStart"})
        defineApi(P, n, -1, [](Call&) -> uint32_t { return 0; });
    defineApi(P, "__PM_getRMvect", -1, [](Call& c) -> uint32_t { mem->wd(c.a(1), 0); return 0; });
    defineApi(P, "__PM_setRMvect", -1, [](Call&) -> uint32_t { return 0; });
    defineApi(P, "_VF_available", -1, [](Call&) -> uint32_t { return 0; });
    defineApi(P, "_VF_init", -1, [](Call&) -> uint32_t { return 0; });
    defineApi(P, "_VF_exit", -1, [](Call&) -> uint32_t { return 0; });
}

}  // namespace emu

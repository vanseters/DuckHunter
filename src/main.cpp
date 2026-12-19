// Browning Duck Hunter for macOS and Windows: runs the original DUCKHUNT.EXE (Oquirrh Productions, 1998)
// in a purpose-built Win32 environment.
//
// Environment variables for testing:
//   DUCK_DATA=<dir>      use this data folder instead of the per-user one
//   DUCK_HEADLESS=1      no window or sound device
//   DUCK_SCRIPT=<file>   scripted input: wait <ms> | move x y | click x y [right] | down/up x y |
//                        key <name|vk> | type <text> | shot <file.bmp> | hunt <n> | log <msg> | quit
//                        ("hunt n" fires at the next n large moving targets, for automated play testing)
//   DUCK_WAVDUMP=<file>  headless: write the mixed sound output (raw 44.1 kHz s16 stereo)
//   DUCK_LOG=<file>      log file (default stderr); DUCK_TRACE=1 logs every API call
//   DUCK_SPEED=<x>       clock multiplier for headless runs
#include <SDL.h>

#include <cstdio>
#include <filesystem>
#include <string>

#include "cpu.h"
#include "emu.h"
#include "gameicon.h"
#include "host.h"
#include "importer.h"
#include "user.h"
#include "vfs.h"

namespace fs = std::filesystem;

namespace emu {
void setupProcess(const std::string& cmdLine);
void pumpHost();
extern uint32_t g_presentCount;
}

static std::string dataDirectory() {
    if (const char* d = getenv("DUCK_DATA")) return d;
    char* p = SDL_GetPrefPath("Oquirrh", "Browning Duck Hunter");
    std::string s = p ? p : "./duckhunter-data/";
    SDL_free(p);
    while (!s.empty() && (s.back() == '/' || s.back() == '\\')) s.pop_back();
    return s;
}

static void dumpState(cpu::CPU& c) {
    emu::log("CPU state: EIP=%08x EAX=%08x EBX=%08x ECX=%08x EDX=%08x ESI=%08x EDI=%08x EBP=%08x ESP=%08x FL=%08x",
             c.eip, c.r[cpu::EAX], c.r[cpu::EBX], c.r[cpu::ECX], c.r[cpu::EDX], c.r[cpu::ESI], c.r[cpu::EDI],
             c.r[cpu::EBP], c.r[cpu::ESP], c.flags);
    std::string st = "stack:";
    for (int i = 0; i < 12; i++) {
        char b[16];
        snprintf(b, sizeof b, " %08x", c.mem.rd(c.r[cpu::ESP] + 4 * i));
        st += b;
    }
    emu::log("%s", st.c_str());
}

int main(int argc, char** argv) {
    bool headless = getenv("DUCK_HEADLESS") != nullptr;
    emu::g_trace = getenv("DUCK_TRACE") != nullptr;
    if (!host::init("Browning Duck Hunter", headless)) {
        fprintf(stderr, "Could not start SDL: %s\n", SDL_GetError());
        return 1;
    }
    if (const char* s = getenv("DUCK_SCRIPT")) host::loadScript(s);

    std::string data = dataDirectory();
    if (argc >= 3 && std::string(argv[1]) == "--import") {  // command-line import (testing)
        std::string err;
        bool ok = importCD(argv[2], data, [](float f) { fprintf(stderr, "\rimporting %3d%%", (int)(f * 100)); }, err);
        fprintf(stderr, "\n%s\n", ok ? "imported" : err.c_str());
        host::shutdown();
        return ok ? 0 : 1;
    }
    if (argc >= 3 && std::string(argv[1]) == "--welcome-shot") {  // documentation/testing
        void welcomeShot(const std::string& path, const std::string& status);
        welcomeShot(argv[2], argc >= 4 ? argv[3] : "");
        host::shutdown();
        return 0;
    }
    if (!cdImported(data)) {
        if (headless || !runWelcome(data)) { host::shutdown(); return 0; }
    }
    prepareDrives(data);
    {
        // The game's own icon, from the DUCKHUNT.EXE copied off the user's CD: window, Dock and taskbar,
        // and on the Mac also the .app in Finder. Nothing of the game is shipped in the download.
        Icon icon;
        if (extractGameIcon(data + "/C/DUCKHUNT/DUCKHUNT.EXE", icon)) {
#ifdef __APPLE__
            Icon dock = scaleIcon(icon, 8);  // the Dock shows it large
#else
            Icon dock = scaleIcon(icon, 2);  // Windows picks 16/32/48 px from this
#endif
            host::setIcon(dock.argb.data(), dock.w, dock.h);
            if (!headless) {
                Icon finder = scaleIcon(icon, 16);
                host::setAppFileIcon(finder.argb.data(), finder.w, finder.h);
            }
        }
    }
    // A log in the data folder (replaced each launch), for diagnosing problems on other machines.
    if (!getenv("DUCK_LOG")) emu::setLogFile(data + "/duckhunter.log");
    dos::g_vfs.drives['C'] = data + "/C";
    dos::g_vfs.curDrive = 'C';
    dos::g_vfs.curDir['C'] = "\\DUCKHUNT";

    static cpu::Memory memory(emu::MEM_SIZE);
    static cpu::CPU proc(memory);
    emu::mem = &memory;
    emu::cpu = &proc;
    proc.log = [](const std::string& s) { emu::log("%s", s.c_str()); };

    emu::registerKernel32();
    emu::registerUser32();
    emu::registerGdi32();
    emu::registerAdvapi32();
    emu::registerWinmm();
    emu::registerMss();
    emu::registerDdraw();
    emu::registerWinDirect();

    std::string err;
    const std::string exe = "C:\\DUCKHUNT\\DUCKHUNT.EXE";
    {
        // identify the game build (FNV-1a over the whole file)
        FILE* f = fopen(dos::g_vfs.toHost(exe).c_str(), "rb");
        uint32_t h = 2166136261u;
        long size = 0;
        if (f) {
            int ch;
            while ((ch = fgetc(f)) != EOF) { h = (h ^ (uint32_t)ch) * 16777619u; size++; }
            fclose(f);
        }
        emu::log("Browning Duck Hunter port %s; DUCKHUNT.EXE %ld bytes, FNV-1a %08x", DH_VERSION, size, h);
    }
    if (!emu::loadPE(dos::g_vfs.toHost(exe), exe, err)) {
        host::errorBox("Browning Duck Hunter", "Could not load the game: " + err);
        host::shutdown();
        return 1;
    }
    emu::setupProcess(exe);
    // Closing the window does what the game's own "Exit Browning Duck Hunter? Yes" does: it sets the flag
    // that ends the main loop, after which the game saves OPTIONS.DAT (names and bucks) and exits. If the
    // game is busy in a hunt and doesn't get there within 3 seconds, its options-save routine is called
    // directly before quitting. (Addresses are for the 1998 DUCKHUNT.EXE, 633,344 bytes, checked on import.)
    // Only for that exact build: the code at both addresses is checked first.
    static const uint8_t loopCheck[] = {0x83, 0x3d, 0xbc, 0x3a, 0x48, 0x00, 0x00};  // cmp dword [0x483abc], 0
    static const uint8_t saveEntry[] = {0x55, 0x8b, 0xec, 0x83, 0xec, 0x2c};        // push ebp; mov ebp,esp; sub esp,2Ch
    bool knownBuild = memcmp(memory.ptr(0x403427), loopCheck, sizeof loopCheck) == 0 &&
                      memcmp(memory.ptr(0x40fd22), saveEntry, sizeof saveEntry) == 0;
    emu::log("exit/save hooks: %s", knownBuild ? "enabled" : "not this build, window close quits directly");
    if (knownBuild) {
        emu::g_onClose = [] { emu::mem->wd(0x483abc, 1); };
        emu::g_onForcedQuit = [] {
            if (emu::quitRequested()) return;
            emu::log("window closed during play: saving options");
            emu::cpu->call(0x40fd22, {});
        };
    }
    host::showCursor(false);
    static bool stats = getenv("DUCK_STATS") != nullptr;
    proc.periodic = [] {
        emu::pumpHost();
        if (stats) {
            static uint64_t lastT = 0, lastI = 0;
            uint64_t t = host::ticks();
            if (t - lastT >= 5000) {
                static uint32_t lastP = 0;
                uint32_t p = emu::g_presentCount;
                emu::log("stats: %.1f M instructions/s, %.1f frames/s", (double)(emu::cpu->icount - lastI) / (double)(t - lastT) / 1000.0,
                         (double)(p - lastP) * 1000.0 / (double)(t - lastT));
                lastP = p;
                lastT = t;
                lastI = emu::cpu->icount;
            }
        }
    };
    proc.run();

    int code = emu::exitCode();
    if (!proc.fault.empty() && !emu::quitRequested()) {
        emu::log("FAULT: %s", proc.fault.c_str());
        dumpState(proc);
        host::showCursor(true);
        host::errorBox("Browning Duck Hunter", "The game stopped unexpectedly.\n\n" + proc.fault +
                                                   "\n\nDetails are in " + data + "/duckhunter.log");
        code = 1;
    }
    host::shutdown();
    return code;
}

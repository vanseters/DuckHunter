// KERNEL32: process, memory, files, strings.
#include <algorithm>
#include <cctype>
#include <filesystem>

#include "emu.h"
#include "vfs.h"

namespace fs = std::filesystem;

namespace emu {

void setLastError(uint32_t e) { mem->wd(TEB_ADDR + 0x34, e); }

struct FileObj : Object {
    int vh = -1;      // dos::Vfs handle, or -1 for std streams
    int stdNo = -1;
};
struct FindObj : Object {};
struct ModuleObj : Object {
    std::string name;  // lowercase dll name
};

static std::map<uint32_t, std::string> g_modules;  // module handle -> dll name (lowercase)
static uint32_t g_stdHandles[3];

static uint32_t moduleHandle(const std::string& n0) {
    std::string n = n0;
    for (auto& c : n) c = (char)tolower((unsigned char)c);
    size_t sl = n.find_last_of("\\/");
    if (sl != std::string::npos) n = n.substr(sl + 1);
    if (n.find('.') == std::string::npos) n += ".dll";
    static const char* known[] = {"kernel32.dll", "user32.dll", "gdi32.dll", "advapi32.dll", "winmm.dll", "ddraw.dll", "mss32.dll",
                                  "wdir62f.dll", "pmpro62f.dll"};
    for (auto k : known) {
        if (n == k) {
            for (auto& m : g_modules) if (m.second == n) return m.first;
            uint32_t h = 0x70000000u + 0x10000u * (uint32_t)g_modules.size();
            g_modules[h] = n;
            return h;
        }
    }
    return 0;
}

static bool wildMatch(const char* p, const char* s) {
    if (!*p) return !*s;
    if (*p == '*') return wildMatch(p + 1, s) || (*s && wildMatch(p, s + 1));
    if (!*s) return false;
    if (*p == '?' || toupper((unsigned char)*p) == toupper((unsigned char)*s)) return wildMatch(p + 1, s + 1);
    return false;
}

static void fillFindData(uint32_t fd, const std::string& hostPath, const std::string& name) {
    std::error_code ec;
    bool dir = fs::is_directory(hostPath, ec);
    uint64_t size = dir ? 0 : fs::file_size(hostPath, ec);
    memset(mem->ptr(fd), 0, 320);
    mem->wd(fd, dir ? 0x10 : 0x20);
    // fixed timestamp: 1998-03-21
    for (int t = 0; t < 3; t++) { mem->wd(fd + 4 + 8 * t, 0x8e2c5000); mem->wd(fd + 8 + 8 * t, 0x01bd54d8); }
    mem->wd(fd + 28, (uint32_t)(size >> 32));
    mem->wd(fd + 32, (uint32_t)size);
    mem->wstr(fd + 44, name.substr(0, 259));
    std::string alt = dos::upper(name);
    if (alt.size() <= 12) mem->wstr(fd + 304, alt);
}

static int ctype1(unsigned c) {
    int t = 0;
    if (c < 0x80) {
        if (isupper((int)c)) t |= 0x001 | 0x100;
        if (islower((int)c)) t |= 0x002 | 0x100;
        if (isdigit((int)c)) t |= 0x004;
        if (isspace((int)c)) t |= 0x008;
        if (ispunct((int)c)) t |= 0x010;
        if (iscntrl((int)c)) t |= 0x020;
        if (c == ' ' || c == '\t') t |= 0x040;
        if (isxdigit((int)c)) t |= 0x080;
    } else if (c >= 0xc0 && c <= 0xff && c != 0xd7 && c != 0xf7) {
        t |= 0x100 | (c < 0xe0 ? 0x001 : 0x002);
    } else if (c >= 0xa0 && c < 0xc0) t |= 0x010;
    else if (c >= 0x80 && c < 0xa0) t |= 0x020;
    return t;
}

static unsigned mapCase(unsigned c, bool up) {
    if (c < 0x80) return up ? (unsigned)toupper((int)c) : (unsigned)tolower((int)c);
    if (up && c >= 0xe0 && c <= 0xfe && c != 0xf7) return c - 0x20;
    if (!up && c >= 0xc0 && c <= 0xde && c != 0xd7) return c + 0x20;
    return c;
}

// VirtualAlloc reservations: aligned base -> raw heap block
static std::map<uint32_t, std::pair<uint32_t, uint32_t>> g_virt;  // base -> (raw, size)

void registerKernel32() {
    const std::string K = "KERNEL32.dll";
    for (int i = 0; i < 3; i++) {
        auto f = std::make_shared<FileObj>();
        f->stdNo = i;
        g_stdHandles[i] = addHandle(f, HType::File);
    }
    // ---------------------------------------------------------------- process
    defineApi(K, "GetVersion", 0, [](Call&) -> uint32_t { return 0xC3B60004u; });  // Windows 95 (4.0.950)
    defineApi(K, "GetCommandLineA", 0, [](Call&) -> uint32_t { return SCRATCH; });
    defineApi(K, "GetStartupInfoA", 1, [](Call& c) -> uint32_t {
        memset(mem->ptr(c.a(0)), 0, 68);
        mem->wd(c.a(0), 68);
        return 0;
    });
    defineApi(K, "GetModuleHandleA", 1, [](Call& c) -> uint32_t {
        if (!c.a(0)) return IMAGE_BASE;
        std::string n = c.s(0);
        std::string l = dos::upper(n);
        if (l.find("DUCKHUNT") != std::string::npos) return IMAGE_BASE;
        return moduleHandle(n);
    });
    defineApi(K, "GetModuleFileNameA", 3, [](Call& c) -> uint32_t {
        std::string p = c.a(0) == 0 || c.a(0) == IMAGE_BASE ? g_image.path : ("C:\\WINDOWS\\SYSTEM\\" + g_modules[c.a(0)]);
        uint32_t n = c.a(2);
        if (!n) return 0;
        std::string t = p.substr(0, n - 1);
        mem->wstr(c.a(1), t);
        return (uint32_t)t.size();
    });
    defineApi(K, "LoadLibraryA", 1, [](Call& c) -> uint32_t {
        uint32_t h = moduleHandle(c.s(0));
        if (!h) { log("LoadLibraryA(%s) -> not available", c.s(0).c_str()); setLastError(126); }
        return h;
    });
    defineApi(K, "GetProcAddress", 2, [](Call& c) -> uint32_t {
        auto it = g_modules.find(c.a(0));
        if (it == g_modules.end()) return 0;
        std::string name = c.a(1) < 0x10000 ? "#" + std::to_string(c.a(1)) : c.s(1);
        uint32_t a = apiAddress(it->second, name);
        if (!a) log("GetProcAddress(%s, %s) -> not available", it->second.c_str(), name.c_str());
        return a;
    });
    defineApi(K, "GetCurrentProcess", 0, [](Call&) -> uint32_t { return 0xffffffffu; });
    defineApi(K, "GetCurrentProcessId", 0, [](Call&) -> uint32_t { return 1; });
    defineApi(K, "ExitProcess", 1, [](Call& c) -> uint32_t {
        requestQuit((int)c.a(0));
        c.c.halted = true;
        return 0;
    });
    defineApi(K, "TerminateProcess", 2, [](Call& c) -> uint32_t {
        requestQuit((int)c.a(1));
        c.c.halted = true;
        return 1;
    });
    defineApi(K, "GetSystemDirectoryA", 2, [](Call& c) -> uint32_t {
        std::string s = "C:\\WINDOWS\\SYSTEM";
        if (c.a(1) <= s.size()) return (uint32_t)s.size() + 1;
        mem->wstr(c.a(0), s);
        return (uint32_t)s.size();
    });
    defineApi(K, "GetLastError", 0, [](Call&) -> uint32_t { return mem->rd(TEB_ADDR + 0x34); });
    defineApi(K, "SetHandleCount", 1, [](Call& c) -> uint32_t { return c.a(0); });
    defineApi(K, "SetConsoleCtrlHandler", 2, [](Call&) -> uint32_t { return 1; });
    defineApi(K, "GetEnvironmentStrings", 0, [](Call&) -> uint32_t {
        static uint32_t env = 0;
        if (!env) env = alloc(16);
        return env;
    });
    defineApi(K, "GetEnvironmentStringsW", 0, [](Call&) -> uint32_t {
        static uint32_t env = 0;
        if (!env) env = alloc(16);
        return env;
    });
    defineApi(K, "FreeEnvironmentStringsA", 1, [](Call&) -> uint32_t { return 1; });
    defineApi(K, "FreeEnvironmentStringsW", 1, [](Call&) -> uint32_t { return 1; });
    defineApi(K, "SetEnvironmentVariableA", 2, [](Call&) -> uint32_t { return 1; });
    defineApi(K, "OutputDebugStringA", 1, [](Call& c) -> uint32_t {
        log("OutputDebugString: %s", c.s(0).c_str());
        return 0;
    });
    defineApi(K, "DebugBreak", 0, [](Call&) -> uint32_t { log("DebugBreak"); return 0; });
    defineApi(K, "RaiseException", 4, [](Call& c) -> uint32_t {
        char b[96];
        snprintf(b, sizeof b, "RaiseException(%08x)", c.a(0));
        c.c.fault = b;
        return 0;
    });
    defineApi(K, "UnhandledExceptionFilter", 1, [](Call&) -> uint32_t { return 1; });
    defineApi(K, "RtlUnwind", 4, [](Call& c) -> uint32_t {
        // pop SEH frames up to the target frame (no __finally handlers are run)
        if (c.a(0)) mem->wd(TEB_ADDR, c.a(0));
        return 0;
    });
    defineApi(K, "InterlockedIncrement", 1, [](Call& c) -> uint32_t {
        uint32_t v = mem->rd(c.a(0)) + 1;
        mem->wd(c.a(0), v);
        return v;
    });
    defineApi(K, "InterlockedDecrement", 1, [](Call& c) -> uint32_t {
        uint32_t v = mem->rd(c.a(0)) - 1;
        mem->wd(c.a(0), v);
        return v;
    });
    defineApi(K, "IsBadReadPtr", 2, [](Call& c) -> uint32_t { return mem->valid(c.a(0), c.a(1)) && c.a(0) >= 0x1000 ? 0 : 1; });
    defineApi(K, "IsBadWritePtr", 2, [](Call& c) -> uint32_t { return mem->valid(c.a(0), c.a(1)) && c.a(0) >= 0x1000 ? 0 : 1; });

    // ---------------------------------------------------------------- memory
    defineApi(K, "HeapCreate", 3, [](Call&) -> uint32_t { return 0x00050000; });
    defineApi(K, "HeapDestroy", 1, [](Call&) -> uint32_t { return 1; });
    defineApi(K, "HeapAlloc", 3, [](Call& c) -> uint32_t { return alloc(c.a(2) ? c.a(2) : 1); });
    defineApi(K, "HeapFree", 3, [](Call& c) -> uint32_t { free(c.a(2)); return 1; });
    defineApi(K, "HeapValidate", 3, [](Call&) -> uint32_t { return 1; });
    defineApi(K, "HeapReAlloc", 4, [](Call& c) -> uint32_t {
        uint32_t p = c.a(2), size = c.a(3) ? c.a(3) : 1;
        if (c.a(1) & 0x10) return resizeInPlace(p, size) ? p : 0;  // HEAP_REALLOC_IN_PLACE_ONLY
        return realloc(p, size);
    });
    defineApi(K, "VirtualAlloc", 4, [](Call& c) -> uint32_t {
        uint32_t addr = c.a(0), size = c.a(1), type = c.a(2);
        if (addr) {
            // commit inside an existing reservation
            for (auto& v : g_virt) {
                if (addr >= v.first && addr + size <= v.first + v.second.second) return addr & ~0xfffu;
            }
            if (!(type & 0x2000)) return 0;
        }
        uint32_t sz = (size + 0xfff) & ~0xfffu;
        uint32_t raw = alloc(sz + 0x10000);
        if (!raw) return 0;
        uint32_t base = (raw + 0xffff) & ~0xffffu;
        g_virt[base] = {raw, sz};
        return base;
    });
    defineApi(K, "VirtualFree", 3, [](Call& c) -> uint32_t {
        if (c.a(2) & 0x8000) {  // MEM_RELEASE
            auto it = g_virt.find(c.a(0));
            if (it == g_virt.end()) return 0;
            free(it->second.first);
            g_virt.erase(it);
        } else {
            // MEM_DECOMMIT: memory must read back as zero if committed again
            uint32_t a = c.a(0), n = c.a(1);
            if (mem->valid(a, n)) memset(mem->ptr(a), 0, n);
        }
        return 1;
    });

    // ---------------------------------------------------------------- strings / code pages
    defineApi(K, "GetACP", 0, [](Call&) -> uint32_t { return 1252; });
    defineApi(K, "GetOEMCP", 0, [](Call&) -> uint32_t { return 437; });
    defineApi(K, "GetCPInfo", 2, [](Call& c) -> uint32_t {
        memset(mem->ptr(c.a(1)), 0, 20);
        mem->wd(c.a(1), 1);       // MaxCharSize
        mem->wb(c.a(1) + 4, '?');  // DefaultChar
        return 1;
    });
    defineApi(K, "MultiByteToWideChar", 6, [](Call& c) -> uint32_t {
        uint32_t src = c.a(2), dst = c.a(4);
        int32_t n = c.i(3), cap = c.i(5);
        if (n < 0) n = (int32_t)mem->str(src).size() + 1;
        if (cap == 0) return (uint32_t)n;
        int32_t m = std::min(n, cap);
        for (int32_t i = 0; i < m; i++) mem->ww(dst + 2 * i, mem->rb(src + i));
        return (uint32_t)m;
    });
    defineApi(K, "WideCharToMultiByte", 8, [](Call& c) -> uint32_t {
        uint32_t src = c.a(2), dst = c.a(4);
        int32_t n = c.i(3), cap = c.i(5);
        if (n < 0) { n = 0; while (mem->rw(src + 2 * n)) n++; n++; }
        if (cap == 0) return (uint32_t)n;
        int32_t m = std::min(n, cap);
        for (int32_t i = 0; i < m; i++) {
            uint16_t w = mem->rw(src + 2 * i);
            mem->wb(dst + i, w < 256 ? (uint8_t)w : '?');
        }
        return (uint32_t)m;
    });
    defineApi(K, "GetStringTypeA", 5, [](Call& c) -> uint32_t {
        int32_t n = c.i(3);
        if (n < 0) n = (int32_t)c.s(2).size() + 1;
        for (int32_t i = 0; i < n; i++) mem->ww(c.a(4) + 2 * i, (uint16_t)ctype1(mem->rb(c.a(2) + i)));
        return 1;
    });
    defineApi(K, "GetStringTypeW", 4, [](Call& c) -> uint32_t {
        int32_t n = c.i(2);
        if (n < 0) { n = 0; while (mem->rw(c.a(1) + 2 * n)) n++; n++; }
        for (int32_t i = 0; i < n; i++) {
            uint16_t w = mem->rw(c.a(1) + 2 * i);
            mem->ww(c.a(3) + 2 * i, (uint16_t)(w < 256 ? ctype1(w) : 0x100));
        }
        return 1;
    });
    defineApi(K, "LCMapStringA", 6, [](Call& c) -> uint32_t {
        uint32_t flags = c.a(1), src = c.a(2), dst = c.a(4);
        int32_t n = c.i(3), cap = c.i(5);
        if (n < 0) n = (int32_t)mem->str(src).size() + 1;
        if (cap == 0) return (uint32_t)n;
        int32_t m = std::min(n, cap);
        for (int32_t i = 0; i < m; i++) {
            unsigned ch = mem->rb(src + i);
            if (flags & 0x100) ch = mapCase(ch, false);
            if (flags & 0x200) ch = mapCase(ch, true);
            mem->wb(dst + i, (uint8_t)ch);
        }
        return (uint32_t)m;
    });
    defineApi(K, "LCMapStringW", 6, [](Call& c) -> uint32_t {
        uint32_t flags = c.a(1), src = c.a(2), dst = c.a(4);
        int32_t n = c.i(3), cap = c.i(5);
        if (n < 0) { n = 0; while (mem->rw(src + 2 * n)) n++; n++; }
        if (cap == 0) return (uint32_t)n;
        int32_t m = std::min(n, cap);
        for (int32_t i = 0; i < m; i++) {
            unsigned ch = mem->rw(src + 2 * i);
            if (ch < 256) {
                if (flags & 0x100) ch = mapCase(ch, false);
                if (flags & 0x200) ch = mapCase(ch, true);
            }
            mem->ww(dst + 2 * i, (uint16_t)ch);
        }
        return (uint32_t)m;
    });
    auto cmp = [](uint32_t flags, const std::vector<unsigned>& a, const std::vector<unsigned>& b) -> uint32_t {
        size_t n = std::min(a.size(), b.size());
        for (size_t i = 0; i < n; i++) {
            unsigned x = a[i], y = b[i];
            if (flags & 1) { x = mapCase(x, false); y = mapCase(y, false); }
            if (x != y) return x < y ? 1 : 3;
        }
        return a.size() == b.size() ? 2 : (a.size() < b.size() ? 1 : 3);
    };
    defineApi(K, "CompareStringA", 6, [cmp](Call& c) -> uint32_t {
        auto get = [&](uint32_t p, int32_t n) {
            std::vector<unsigned> v;
            if (n < 0) { std::string s = mem->str(p); for (unsigned char ch : s) v.push_back(ch); }
            else for (int32_t i = 0; i < n; i++) v.push_back(mem->rb(p + i));
            return v;
        };
        return cmp(c.a(1), get(c.a(2), c.i(3)), get(c.a(4), c.i(5)));
    });
    defineApi(K, "CompareStringW", 6, [cmp](Call& c) -> uint32_t {
        auto get = [&](uint32_t p, int32_t n) {
            std::vector<unsigned> v;
            if (n < 0) { for (uint32_t i = 0; mem->rw(p + 2 * i); i++) v.push_back(mem->rw(p + 2 * i)); }
            else for (int32_t i = 0; i < n; i++) v.push_back(mem->rw(p + 2 * i));
            return v;
        };
        return cmp(c.a(1), get(c.a(2), c.i(3)), get(c.a(4), c.i(5)));
    });

    // ---------------------------------------------------------------- files
    defineApi(K, "GetStdHandle", 1, [](Call& c) -> uint32_t {
        int32_t n = c.i(0);
        if (n == -10) return g_stdHandles[0];
        if (n == -11) return g_stdHandles[1];
        if (n == -12) return g_stdHandles[2];
        return 0xffffffffu;
    });
    defineApi(K, "SetStdHandle", 2, [](Call&) -> uint32_t { return 1; });
    defineApi(K, "GetFileType", 1, [](Call& c) -> uint32_t {
        auto f = handleAs<FileObj>(c.a(0));
        if (!f) return 0;
        return f->stdNo >= 0 ? 2 : 1;
    });
    defineApi(K, "CreateFileA", 7, [](Call& c) -> uint32_t {
        std::string name = c.s(0);
        uint32_t access = c.a(1), disp = c.a(4);
        bool exists = dos::g_vfs.exists(name) && !dos::g_vfs.isDir(name);
        bool write = access & 0x40000000u;
        if ((disp == 3 || disp == 5) && !exists) { setLastError(2); return 0xffffffffu; }
        if (disp == 1 && exists) { setLastError(80); return 0xffffffffu; }
        bool create = disp == 1 || disp == 2 || disp == 4;
        bool trunc = disp == 2 || disp == 5;
        int vh = dos::g_vfs.open(name, write ? 2 : 0, create, trunc);
        if (vh < 0) {
            log("CreateFileA(%s) failed", name.c_str());
            setLastError(exists ? 5 : 3);
            return 0xffffffffu;
        }
        auto f = std::make_shared<FileObj>();
        f->vh = vh;
        setLastError((disp == 2 || disp == 4) && exists ? 183 : 0);
        return addHandle(f, HType::File);
    });
    defineApi(K, "CloseHandle", 1, [](Call& c) -> uint32_t {
        auto f = handleAs<FileObj>(c.a(0));
        if (f && f->vh >= 0) dos::g_vfs.close(f->vh);
        if (f && f->stdNo >= 0) return 1;
        closeHandle(c.a(0));
        return 1;
    });
    defineApi(K, "ReadFile", 5, [](Call& c) -> uint32_t {
        auto f = handleAs<FileObj>(c.a(0));
        uint32_t n = 0;
        if (f && f->vh >= 0) {
            auto* vf = dos::g_vfs.get(f->vh);
            if (vf && mem->valid(c.a(1), c.a(2))) n = (uint32_t)fread(mem->ptr(c.a(1)), 1, c.a(2), vf->f);
        }
        if (c.a(3)) mem->wd(c.a(3), n);
        return f ? 1 : 0;
    });
    defineApi(K, "WriteFile", 5, [](Call& c) -> uint32_t {
        auto f = handleAs<FileObj>(c.a(0));
        uint32_t n = 0;
        if (f && f->vh >= 0) {
            auto* vf = dos::g_vfs.get(f->vh);
            if (vf && mem->valid(c.a(1), c.a(2))) n = (uint32_t)fwrite(mem->ptr(c.a(1)), 1, c.a(2), vf->f);
        } else if (f) {
            std::string s((const char*)mem->ptr(c.a(1)), c.a(2));
            log("stdio: %s", s.c_str());
            n = c.a(2);
        }
        if (c.a(3)) mem->wd(c.a(3), n);
        return f ? 1 : 0;
    });
    defineApi(K, "SetFilePointer", 4, [](Call& c) -> uint32_t {
        auto f = handleAs<FileObj>(c.a(0));
        if (!f || f->vh < 0) return 0xffffffffu;
        auto* vf = dos::g_vfs.get(f->vh);
        if (!vf) return 0xffffffffu;
        int whence = c.a(3) == 0 ? SEEK_SET : c.a(3) == 1 ? SEEK_CUR : SEEK_END;
        fseek(vf->f, (long)c.i(1), whence);
        if (c.a(2)) mem->wd(c.a(2), 0);
        return (uint32_t)ftell(vf->f);
    });
    defineApi(K, "GetFileSize", 2, [](Call& c) -> uint32_t {
        auto f = handleAs<FileObj>(c.a(0));
        if (!f || f->vh < 0) return 0xffffffffu;
        auto* vf = dos::g_vfs.get(f->vh);
        long cur = ftell(vf->f);
        fseek(vf->f, 0, SEEK_END);
        long size = ftell(vf->f);
        fseek(vf->f, cur, SEEK_SET);
        if (c.a(1)) mem->wd(c.a(1), 0);
        return (uint32_t)size;
    });
    defineApi(K, "SetEndOfFile", 1, [](Call& c) -> uint32_t {
        auto f = handleAs<FileObj>(c.a(0));
        if (!f || f->vh < 0) return 0;
        auto* vf = dos::g_vfs.get(f->vh);
        fflush(vf->f);
        long pos = ftell(vf->f);
        std::error_code ec;
        fs::resize_file(dos::g_vfs.toHost(vf->dosPath), (uintmax_t)pos, ec);
        return ec ? 0 : 1;
    });
    defineApi(K, "FlushFileBuffers", 1, [](Call& c) -> uint32_t {
        auto f = handleAs<FileObj>(c.a(0));
        if (f && f->vh >= 0) if (auto* vf = dos::g_vfs.get(f->vh)) fflush(vf->f);
        return 1;
    });
    defineApi(K, "DeleteFileA", 1, [](Call& c) -> uint32_t {
        std::string h = dos::g_vfs.toHost(c.s(0));
        std::error_code ec;
        if (h.empty() || !fs::remove(h, ec)) { setLastError(2); return 0; }
        return 1;
    });
    defineApi(K, "GetFileAttributesA", 1, [](Call& c) -> uint32_t {
        std::string n = c.s(0);
        if (!dos::g_vfs.exists(n)) { setLastError(2); return 0xffffffffu; }
        return dos::g_vfs.isDir(n) ? 0x10 : 0x20;
    });
    defineApi(K, "FindFirstFileA", 2, [](Call& c) -> uint32_t {
        std::string pat = dos::g_vfs.absolute(c.s(0));
        size_t sl = pat.find_last_of('\\');
        std::string dir = pat.substr(0, sl == 2 ? 3 : sl), mask = pat.substr(sl + 1);
        for (auto& n : dos::g_vfs.list(dir)) {
            if (wildMatch(mask.c_str(), n.c_str())) {
                fillFindData(c.a(1), dos::g_vfs.toHost(dir + "\\" + n), n);
                return addHandle(std::make_shared<FindObj>(), HType::Find);
            }
        }
        setLastError(2);
        return 0xffffffffu;
    });
    defineApi(K, "FindClose", 1, [](Call& c) -> uint32_t { closeHandle(c.a(0)); return 1; });
}

}  // namespace emu

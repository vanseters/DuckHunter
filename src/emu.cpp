// Guest memory, heap, API thunks, handle table and the PE loader.
#include "emu.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <fstream>

namespace emu {

cpu::Memory* mem = nullptr;
cpu::CPU* cpu = nullptr;
bool g_trace = false;
Image g_image;

static FILE* g_logFile = nullptr;
void setLogFile(const std::string& path) {
    FILE* f = fopen(path.c_str(), "w");
    if (f) g_logFile = f;
}
void log(const char* fmt, ...) {
    char b[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if (!g_logFile) {
        const char* p = getenv("DUCK_LOG");
        g_logFile = p ? fopen(p, "w") : stderr;
        if (!g_logFile) g_logFile = stderr;
    }
    fprintf(g_logFile, "%s\n", b);
    fflush(g_logFile);
}

// ------------------------------------------------------------------------------------------ heap
// First-fit allocator over [HEAP_BASE, MEM_SIZE). Blocks are 16-byte aligned.
static std::map<uint32_t, uint32_t> g_free;            // addr -> size
static std::unordered_map<uint32_t, uint32_t> g_used;  // addr -> size

static bool g_heapReady = false;
static void heapInit() {
    g_free.clear();
    g_used.clear();
    g_free[HEAP_BASE] = MEM_SIZE - HEAP_BASE;
    g_heapReady = true;
}

uint32_t alloc(uint32_t size, bool zero) {
    if (!g_heapReady) heapInit();
    uint32_t need = std::max<uint32_t>(16, (size + 15) & ~15u);
    for (auto it = g_free.begin(); it != g_free.end(); ++it) {
        if (it->second < need) continue;
        uint32_t addr = it->first, rest = it->second - need;
        g_free.erase(it);
        if (rest) g_free[addr + need] = rest;
        g_used[addr] = need;
        if (zero) memset(mem->ptr(addr), 0, need);
        return addr;
    }
    log("out of guest memory allocating %u bytes", size);
    return 0;
}

void free(uint32_t addr) {
    auto it = g_used.find(addr);
    if (it == g_used.end()) return;
    uint32_t size = it->second;
    g_used.erase(it);
    auto nx = g_free.lower_bound(addr);
    if (nx != g_free.end() && addr + size == nx->first) { size += nx->second; nx = g_free.erase(nx); }
    if (nx != g_free.begin()) {
        auto pv = std::prev(nx);
        if (pv->first + pv->second == addr) { pv->second += size; return; }
    }
    g_free[addr] = size;
}

uint32_t allocSize(uint32_t addr) {
    auto it = g_used.find(addr);
    return it == g_used.end() ? 0 : it->second;
}

bool resizeInPlace(uint32_t addr, uint32_t size) {
    uint32_t old = allocSize(addr);
    if (!old) return false;
    uint32_t need = std::max<uint32_t>(16, (size + 15) & ~15u);
    if (need <= old) {
        if (old - need >= 64) {  // give the tail back
            g_used[addr] = need;
            g_used[addr + need] = old - need;
            free(addr + need);
        }
        return true;
    }
    auto nx = g_free.find(addr + old);
    if (nx == g_free.end() || old + nx->second < need) return false;
    uint32_t extra = need - old, nsize = nx->second;
    g_free.erase(nx);
    if (nsize > extra) g_free[addr + need] = nsize - extra;
    memset(mem->ptr(addr + old), 0, extra);
    g_used[addr] = need;
    return true;
}

uint32_t realloc(uint32_t addr, uint32_t size) {
    if (!addr) return alloc(size);
    uint32_t old = allocSize(addr);
    if (!old) return 0;
    if (resizeInPlace(addr, size)) return addr;
    uint32_t n = alloc(size);
    if (!n) return 0;
    memcpy(mem->ptr(n), mem->ptr(addr), std::min(old, size));
    free(addr);
    return n;
}

uint32_t allocString(const std::string& s) {
    uint32_t a = alloc((uint32_t)s.size() + 1);
    mem->wstr(a, s);
    return a;
}

// ------------------------------------------------------------------------------------------ thunks
struct Api {
    std::string name;
    int argc;
    ApiFn fn;
};
static std::vector<Api> g_apis;
static std::map<std::string, uint32_t> g_byName;  // "dll!name" (dll lowercase) -> thunk address

static std::string lower(std::string s) {
    for (auto& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

uint32_t defineThunk(const std::string& label, int argc, ApiFn fn) {
    uint32_t addr = THUNK_BASE + 4 * (uint32_t)g_apis.size();
    if (addr >= THUNK_BASE + THUNK_SIZE) { log("thunk table full"); return 0; }
    g_apis.push_back({label, argc, std::move(fn)});
    return addr;
}

uint32_t defineApi(const std::string& dll, const std::string& name, int argc, ApiFn fn) {
    uint32_t a = defineThunk(dll + "!" + name, argc, std::move(fn));
    g_byName[lower(dll) + "!" + name] = a;
    return a;
}

uint32_t apiAddress(const std::string& dll, const std::string& name) {
    std::string d = lower(dll);
    if (d.size() < 4 || d.substr(d.size() - 4) != ".dll") d += ".dll";
    auto it = g_byName.find(d + "!" + name);
    return it == g_byName.end() ? 0 : it->second;
}

static void onTrap(cpu::CPU& c, uint32_t addr) {
    uint32_t idx = (addr - THUNK_BASE) / 4;
    if (idx >= g_apis.size() || (addr & 3)) {
        c.fault = "jump into the API thunk area at an unknown address";
        return;
    }
    Api& api = g_apis[idx];
    if (g_trace) {
        char b[256];
        int n = snprintf(b, sizeof b, "%s(", api.name.c_str());
        for (int i = 0; i < std::min(api.argc, 8); i++) n += snprintf(b + n, sizeof b - n, "%s%x", i ? "," : "", c.arg(i));
        uint32_t ra = c.mem.rd(c.r[cpu::ESP]);
        snprintf(b + n, sizeof b - n, ") from %08x", ra);
        log("%s", b);
    }
    Call call{c};
    uint32_t ret = api.fn(call);
    if (!c.fault.empty() || c.halted) return;
    uint32_t ra = c.pop32();
    if (api.argc > 0) c.r[cpu::ESP] += 4 * api.argc;
    c.eip = ra;
    c.r[cpu::EAX] = ret;
}

// ------------------------------------------------------------------------------------------ handles
static std::unordered_map<uint32_t, std::shared_ptr<Object>> g_handles;
static uint32_t g_nextHandle = 0x1000;

uint32_t addHandle(std::shared_ptr<Object> o, HType t) {
    o->type = t;
    uint32_t h = g_nextHandle;
    g_nextHandle += 4;
    g_handles[h] = std::move(o);
    return h;
}
std::shared_ptr<Object> getHandle(uint32_t h) {
    auto it = g_handles.find(h);
    return it == g_handles.end() ? nullptr : it->second;
}
void closeHandle(uint32_t h) { g_handles.erase(h); }

// ------------------------------------------------------------------------------------------ PE loader
bool loadPE(const std::string& hostPath, const std::string& dosPath, std::string& err) {
    std::ifstream f(hostPath, std::ios::binary);
    if (!f) { err = "cannot open " + hostPath; return false; }
    std::vector<uint8_t> d((std::istreambuf_iterator<char>(f)), {});
    auto rd16 = [&](size_t o) -> uint32_t { return o + 2 <= d.size() ? d[o] | (d[o + 1] << 8) : 0; };
    auto rd32 = [&](size_t o) -> uint32_t { return o + 4 <= d.size() ? rd16(o) | (rd16(o + 2) << 16) : 0; };
    if (rd16(0) != 0x5a4d) { err = "not an EXE"; return false; }
    uint32_t pe = rd32(0x3c);
    if (rd32(pe) != 0x4550) { err = "not a PE file"; return false; }
    uint32_t nsec = rd16(pe + 6), optSize = rd16(pe + 20);
    uint32_t opt = pe + 24;
    uint32_t base = rd32(opt + 28);
    if (base != IMAGE_BASE) { err = "unexpected image base"; return false; }
    g_image.base = base;
    g_image.entry = base + rd32(opt + 16);
    g_image.size = rd32(opt + 56);
    uint32_t hdrSize = rd32(opt + 60);
    g_image.path = dosPath;
    memcpy(mem->ptr(base), d.data(), std::min<size_t>(hdrSize, d.size()));
    uint32_t sec = opt + optSize;
    for (uint32_t i = 0; i < nsec; i++, sec += 40) {
        uint32_t vsize = rd32(sec + 8), va = rd32(sec + 12), rsize = rd32(sec + 16), roff = rd32(sec + 20);
        uint32_t n = std::min(rsize, vsize ? std::max(vsize, rsize) : rsize);
        if (roff + n > d.size()) n = (uint32_t)(d.size() > roff ? d.size() - roff : 0);
        memcpy(mem->ptr(base + va), d.data() + roff, n);
    }
    // imports
    uint32_t impRva = rd32(opt + 96 + 8);
    if (impRva) {
        for (uint32_t desc = base + impRva;; desc += 20) {
            uint32_t ilt = mem->rd(desc), nameRva = mem->rd(desc + 12), iat = mem->rd(desc + 16);
            if (!nameRva) break;
            std::string dll = mem->str(base + nameRva);
            if (!ilt) ilt = iat;
            for (uint32_t k = 0;; k++) {
                uint32_t e = mem->rd(base + ilt + 4 * k);
                if (!e) break;
                std::string name = (e & 0x80000000u) ? ("#" + std::to_string(e & 0xffff)) : mem->str(base + e + 2);
                uint32_t a = apiAddress(dll, name);
                if (!a) {
                    std::string full = dll + "!" + name;
                    log("unimplemented import %s", full.c_str());
                    a = defineThunk(full, 0, [full](Call& c) -> uint32_t {
                        c.c.fault = "call to unimplemented " + full;
                        return 0;
                    });
                }
                mem->wd(base + iat + 4 * k, a);
            }
        }
    }
    g_image.rsrc = rd32(opt + 96 + 16) ? base + rd32(opt + 96 + 16) : 0;
    g_image.rsrcSize = rd32(opt + 96 + 20);
    return true;
}

// Resource directory walk: type -> name -> first language.
static uint32_t rsrcEntry(uint32_t dir, uint32_t id) {
    uint32_t nNamed = mem->rw(dir + 12), nId = mem->rw(dir + 14);
    for (uint32_t i = 0; i < nNamed + nId; i++) {
        uint32_t e = dir + 16 + 8 * i;
        uint32_t name = mem->rd(e);
        if (!(name & 0x80000000u) && name == id) return mem->rd(e + 4);
    }
    return 0xffffffffu;
}

uint32_t findResource(uint32_t type, uint32_t name, uint32_t* size) {
    if (!g_image.rsrc) return 0;
    uint32_t root = g_image.rsrc;
    uint32_t t = rsrcEntry(root, type);
    if (t == 0xffffffffu || !(t & 0x80000000u)) return 0;
    uint32_t n = rsrcEntry(root + (t & 0x7fffffff), name);
    if (n == 0xffffffffu) return 0;
    uint32_t leaf = n;
    if (leaf & 0x80000000u) {
        uint32_t ldir = root + (leaf & 0x7fffffff);
        if (mem->rw(ldir + 12) + mem->rw(ldir + 14) == 0) return 0;
        leaf = mem->rd(ldir + 16 + 4);
        if (leaf & 0x80000000u) return 0;
    }
    uint32_t de = root + leaf;
    if (size) *size = mem->rd(de + 4);
    return g_image.base + mem->rd(de);
}

// ------------------------------------------------------------------------------------------ setup
void setupProcess(const std::string& cmdLine);
void setupProcess(const std::string& cmdLine) {
    // thread information block
    mem->wd(TEB_ADDR + 0x00, 0xffffffffu);  // SEH chain end
    mem->wd(TEB_ADDR + 0x04, STACK_TOP);
    mem->wd(TEB_ADDR + 0x08, STACK_LIMIT);
    mem->wd(TEB_ADDR + 0x18, TEB_ADDR);
    mem->wd(TEB_ADDR + 0x20, 1);  // process id
    mem->wd(TEB_ADDR + 0x24, 2);  // thread id
    mem->wd(TEB_ADDR + 0x30, PEB_ADDR);
    mem->wd(PEB_ADDR + 0x08, IMAGE_BASE);
    mem->wstr(SCRATCH, cmdLine);
    // the sentinel return address is a HLT so a stray return stops cleanly
    mem->wb(RET_SENTINEL, 0xf4);
    for (uint32_t a = THUNK_BASE; a < THUNK_BASE + THUNK_SIZE; a++) mem->wb(a, 0xcc);
    cpu->selBase[0x3b >> 3] = TEB_ADDR;
    cpu->trapBase = THUNK_BASE;
    cpu->trapSize = THUNK_SIZE;
    cpu->returnAddr = RET_SENTINEL;
    cpu->trap = onTrap;
    cpu->loadSeg(cpu::CS, 0x1b);
    cpu->loadSeg(cpu::DS, 0x23);
    cpu->loadSeg(cpu::ES, 0x23);
    cpu->loadSeg(cpu::SS, 0x23);
    cpu->loadSeg(cpu::FS, 0x3b);
    cpu->loadSeg(cpu::GS, 0);
    cpu->r[cpu::ESP] = STACK_TOP - 16;
    cpu->eip = g_image.entry;
}

}  // namespace emu

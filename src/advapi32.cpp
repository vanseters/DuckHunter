// ADVAPI32 registry (the game's own HKLM\SOFTWARE\Oquirrh\Settings key) and WINMM.
#include <cstdlib>

#include "emu.h"
#include "host.h"
#include "user.h"

namespace emu {

struct RegValue {
    uint32_t type;
    std::vector<uint8_t> data;
};
static std::map<std::string, std::map<std::string, RegValue>> g_reg;  // key path (upper) -> values

struct KeyObj : Object {
    std::string path;
};

static void setSz(const std::string& key, const std::string& name, const std::string& v) {
    RegValue r{1, std::vector<uint8_t>(v.begin(), v.end())};
    r.data.push_back(0);
    g_reg[dos_upper(key)][dos_upper(name)] = r;
}
static void setDword(const std::string& key, const std::string& name, uint32_t v) {
    RegValue r{4, std::vector<uint8_t>(4)};
    memcpy(r.data.data(), &v, 4);
    g_reg[dos_upper(key)][dos_upper(name)] = r;
}

// The values Oquirrh's installer writes. The game reads its data from <CDROM>DuckHunt\ and
// writes options.dat in the current directory (C:\DuckHunt).
static void seedRegistry() {
    const std::string k = "HKLM\\SOFTWARE\\OQUIRRH\\SETTINGS";
    setSz(k, "CDROM", "C:\\");
    setSz(k, "BDHPath", "C:\\DuckHunt\\");
    setDword(k, "DirectSound", 1);
    setDword(k, "DirectX", 1);
    setDword(k, "WinDirect", 0);
    setDword(k, "8bitSound", 0);
    setDword(k, "Debug", getenv("DUCK_GAMEDEBUG") ? 1 : 0);
}

static std::string rootName(uint32_t h) {
    switch (h) {
        case 0x80000000u: return "HKCR";
        case 0x80000001u: return "HKCU";
        case 0x80000002u: return "HKLM";
        case 0x80000003u: return "HKU";
    }
    if (auto k = handleAs<KeyObj>(h)) return k->path;
    return "";
}

void registerAdvapi32() {
    seedRegistry();
    const std::string A = "ADVAPI32.dll";
    auto open = [](Call& c, uint32_t outArg, bool create) -> uint32_t {
        std::string root = rootName(c.a(0));
        if (root.empty()) return 6;
        std::string path = dos_upper(root + "\\" + c.s(1));
        if (!create && !g_reg.count(path)) return 2;
        g_reg[path];
        auto k = std::make_shared<KeyObj>();
        k->path = path;
        mem->wd(c.a(outArg), addHandle(k, HType::RegKey));
        return 0;
    };
    defineApi(A, "RegCreateKeyExA", 9, [open](Call& c) -> uint32_t {
        uint32_t r = open(c, 7, true);
        if (!r && c.a(8)) mem->wd(c.a(8), 2);  // REG_OPENED_EXISTING_KEY
        return r;
    });
    defineApi(A, "RegOpenKeyExA", 5, [open](Call& c) -> uint32_t { return open(c, 4, false); });
    defineApi(A, "RegCloseKey", 1, [](Call& c) -> uint32_t { closeHandle(c.a(0)); return 0; });
    defineApi(A, "RegQueryValueExA", 6, [](Call& c) -> uint32_t {
        auto k = handleAs<KeyObj>(c.a(0));
        if (!k) return 6;
        auto& vals = g_reg[k->path];
        auto it = vals.find(dos_upper(c.s(1)));
        if (it == vals.end()) return 2;
        if (c.a(3)) mem->wd(c.a(3), it->second.type);
        uint32_t need = (uint32_t)it->second.data.size();
        if (c.a(5)) {
            uint32_t cap = mem->rd(c.a(5));
            mem->wd(c.a(5), need);
            if (c.a(4)) {
                if (cap < need) return 234;  // ERROR_MORE_DATA
                mem->write(c.a(4), it->second.data.data(), need);
            }
        }
        return 0;
    });
    defineApi(A, "RegSetValueExA", 6, [](Call& c) -> uint32_t {
        auto k = handleAs<KeyObj>(c.a(0));
        if (!k) return 6;
        RegValue v{c.a(3), std::vector<uint8_t>(c.a(5))};
        mem->read(c.a(4), v.data.data(), c.a(5));
        g_reg[k->path][dos_upper(c.s(1))] = v;
        return 0;
    });
}

uint64_t nowMs() { return host::ticks(); }

void registerWinmm() {
    defineApi("WINMM.dll", "timeGetTime", 0, [](Call&) -> uint32_t { return (uint32_t)nowMs(); });
}

}  // namespace emu

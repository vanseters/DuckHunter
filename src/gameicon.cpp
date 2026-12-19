// Reads the game's own icon out of DUCKHUNT.EXE (copied from the user's CD), so the port's window, Dock,
// taskbar and app icon are the game's without shipping any of its artwork.
#include "gameicon.h"

#include <algorithm>
#include <cstring>
#include <fstream>

namespace {

struct Pe {
    std::vector<uint8_t> d;
    uint32_t rsrcRva = 0, rsrcOff = 0;
    std::vector<std::pair<uint32_t, uint32_t>> secs;  // (rva, raw offset), sizes in secSize
    std::vector<uint32_t> secSize;

    uint32_t u16(size_t o) const { return o + 2 <= d.size() ? (uint32_t)(d[o] | d[o + 1] << 8) : 0; }
    uint32_t u32(size_t o) const { return o + 4 <= d.size() ? u16(o) | u16(o + 2) << 16 : 0; }
    size_t rvaToOff(uint32_t rva) const {
        for (size_t i = 0; i < secs.size(); i++)
            if (rva >= secs[i].first && rva < secs[i].first + secSize[i]) return secs[i].second + (rva - secs[i].first);
        return (size_t)-1;
    }
    // resource directory entry by integer id (or the first entry if id == 0); returns offset value or ~0
    uint32_t entry(uint32_t dir, uint32_t id) const {
        uint32_t n = u16(rsrcOff + dir + 12) + u16(rsrcOff + dir + 14);
        for (uint32_t i = 0; i < n; i++) {
            size_t e = rsrcOff + dir + 16 + 8 * i;
            if (id == 0 || u32(e) == id) return u32(e + 4);
        }
        return ~0u;
    }
    // data of resource type/name (first language); empty if missing
    std::vector<uint8_t> resource(uint32_t type, uint32_t name) const {
        uint32_t t = entry(0, type);
        if (t == ~0u || !(t & 0x80000000u)) return {};
        uint32_t n = entry(t & 0x7fffffff, name);
        if (n == ~0u) return {};
        if (n & 0x80000000u) n = entry(n & 0x7fffffff, 0);
        if (n == ~0u || (n & 0x80000000u)) return {};
        uint32_t rva = u32(rsrcOff + n), size = u32(rsrcOff + n + 4);
        size_t off = rvaToOff(rva);
        if (off == (size_t)-1 || off + size > d.size()) return {};
        return std::vector<uint8_t>(d.begin() + (long)off, d.begin() + (long)(off + size));
    }
};

// An icon image (BITMAPINFOHEADER DIB with XOR and AND masks) -> ARGB, top row first.
bool decodeDib(const std::vector<uint8_t>& b, std::vector<uint32_t>& out, int& w, int& h) {
    if (b.size() < 40) return false;
    auto u16 = [&](size_t o) { return (uint32_t)(b[o] | b[o + 1] << 8); };
    auto u32 = [&](size_t o) { return u16(o) | u16(o + 2) << 16; };
    uint32_t hdr = u32(0);
    w = (int)u32(4);
    h = (int)u32(8) / 2;  // height covers both masks
    int bpp = (int)u16(14);
    uint32_t ncol = u32(32);
    if (w <= 0 || h <= 0 || w > 256 || h > 256) return false;
    if (bpp <= 8 && !ncol) ncol = 1u << bpp;
    size_t pal = hdr, xorOff = pal + 4 * (bpp <= 8 ? ncol : 0);
    size_t xorStride = (size_t)((w * bpp + 31) / 32) * 4, andStride = (size_t)((w + 31) / 32) * 4;
    size_t andOff = xorOff + xorStride * (size_t)h;
    if (andOff + andStride * (size_t)h > b.size() && bpp != 32) return false;
    out.assign((size_t)w * h, 0);
    for (int y = 0; y < h; y++) {
        size_t row = xorOff + xorStride * (size_t)(h - 1 - y);  // bottom-up
        for (int x = 0; x < w; x++) {
            uint32_t c = 0, a = 0xff;
            if (bpp <= 8) {
                int per = 8 / bpp, byte = b[row + (size_t)(x / per)];
                int idx = (byte >> ((per - 1 - x % per) * bpp)) & ((1 << bpp) - 1);
                size_t p = pal + 4 * (size_t)idx;
                c = (uint32_t)b[p + 2] << 16 | (uint32_t)b[p + 1] << 8 | b[p];
            } else if (bpp == 24) {
                size_t p = row + 3 * (size_t)x;
                c = (uint32_t)b[p + 2] << 16 | (uint32_t)b[p + 1] << 8 | b[p];
            } else if (bpp == 32) {
                size_t p = row + 4 * (size_t)x;
                c = (uint32_t)b[p + 2] << 16 | (uint32_t)b[p + 1] << 8 | b[p];
                a = b[p + 3];
            } else return false;
            if (bpp != 32 || a == 0) {
                size_t m = andOff + andStride * (size_t)(h - 1 - y) + (size_t)(x / 8);
                if (m < b.size() && (b[m] >> (7 - x % 8) & 1)) a = 0;  // transparent
                else if (bpp != 32) a = 0xff;
            }
            out[(size_t)y * w + x] = a << 24 | c;
        }
    }
    return true;
}

}  // namespace

bool extractGameIcon(const std::string& exePath, Icon& icon) {
    Pe pe;
    std::ifstream f(exePath, std::ios::binary);
    if (!f) return false;
    pe.d.assign(std::istreambuf_iterator<char>(f), {});
    if (pe.u16(0) != 0x5a4d) return false;
    uint32_t p = pe.u32(0x3c);
    if (pe.u32(p) != 0x4550) return false;
    uint32_t nsec = pe.u16(p + 6), opt = p + 24, sec = opt + pe.u16(p + 20);
    pe.rsrcRva = pe.u32(opt + 96 + 16);
    for (uint32_t i = 0; i < nsec; i++, sec += 40) {
        pe.secs.push_back({pe.u32(sec + 12), pe.u32(sec + 20)});
        pe.secSize.push_back(std::max(pe.u32(sec + 8), pe.u32(sec + 16)));
    }
    size_t ro = pe.rvaToOff(pe.rsrcRva);
    if (!pe.rsrcRva || ro == (size_t)-1) return false;
    pe.rsrcOff = (uint32_t)ro;
    // first icon group; pick its largest, deepest image
    std::vector<uint8_t> grp = pe.resource(14, 0);
    if (grp.size() < 6) return false;
    uint32_t n = grp[4] | grp[5] << 8, bestId = 0, bestScore = 0;
    for (uint32_t i = 0; i < n && 6 + 14 * i + 14 <= grp.size(); i++) {
        const uint8_t* e = &grp[6 + 14 * i];
        uint32_t w = e[0] ? e[0] : 256, bpp = (uint32_t)(e[6] | e[7] << 8), id = (uint32_t)(e[12] | e[13] << 8);
        uint32_t score = w * 64 + bpp;
        if (score > bestScore) { bestScore = score; bestId = id; }
    }
    std::vector<uint8_t> img = pe.resource(3, bestId);
    return !img.empty() && decodeDib(img, icon.argb, icon.w, icon.h);
}

Icon scaleIcon(const Icon& src, int factor) {
    Icon o;
    o.w = src.w * factor;
    o.h = src.h * factor;
    o.argb.resize((size_t)o.w * o.h);
    for (int y = 0; y < o.h; y++)
        for (int x = 0; x < o.w; x++) o.argb[(size_t)y * o.w + x] = src.argb[(size_t)(y / factor) * src.w + x / factor];
    return o;
}

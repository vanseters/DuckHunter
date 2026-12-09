// DirectDraw (DirectX 5 interfaces as used by SciTech MGL's DDRAW8 driver), implemented on guest memory.
// The 8-bit display is converted to true colour here, which is what fixes the palette corruption that
// the original suffers from on Windows 7 and later.
#include <algorithm>
#include <cmath>

#include "emu.h"
#include "host.h"
#include "user.h"

namespace emu {

enum : uint32_t {
    DD_OK = 0,
    E_NOINTERFACE = 0x80004002u,
    DDERR_UNSUPPORTED = 0x80004001u,
    DDERR_GENERIC = 0x80004005u,
    DDERR_INVALIDPARAMS = 0x80070057u,
    DDERR_NOTFOUND = 0x887600ffu,
    DDERR_ALREADYINITIALIZED = 0x88760005u,
    DDERR_NOPALETTEATTACHED = 0x887601a3u,
    DDERR_NOCLIPPERATTACHED = 0x887600cdu,
    DDERR_NOCOLORKEY = 0x887600d7u,
};

struct DDPalette {
    uint32_t iface = 0;
    uint32_t refs = 1;
    uint8_t e[256][4] = {};
};
struct DDSurface {
    uint32_t iface = 0;
    uint32_t refs = 1;
    int w = 0, h = 0, pitch = 0;
    uint32_t bits = 0;        // guest address of pixel memory
    uint32_t caps = 0;
    bool primary = false;
    DDSurface* back = nullptr;   // attached back buffer (flip chain)
    DDSurface* front = nullptr;  // for a back buffer: the front it belongs to
    DDPalette* palette = nullptr;
    uint32_t clipper = 0;
    bool hasSrcKey = false, hasDstKey = false;
    uint32_t srcKeyLo = 0, srcKeyHi = 0, dstKeyLo = 0, dstKeyHi = 0;
    int locks = 0;
};
struct DDraw {
    uint32_t iface1 = 0, iface2 = 0;
    uint32_t refs = 1;
    uint32_t hwnd = 0, coop = 0;
};

static std::map<uint32_t, DDSurface*> g_surfaces;   // interface pointer -> surface
static std::map<uint32_t, DDPalette*> g_palettes;
static DDraw* g_dd = nullptr;
static DDSurface* g_primary = nullptr;
static uint32_t g_vtDD1 = 0, g_vtDD2 = 0, g_vtSurf = 0, g_vtPal = 0, g_vtClip = 0;
static bool g_exclusive = false;
static uint64_t g_lastPresent = 0;

static DDSurface* surf(uint32_t p) {
    auto it = g_surfaces.find(p);
    return it == g_surfaces.end() ? nullptr : it->second;
}

static bool guidIs(uint32_t p, uint32_t d1, uint16_t d2, uint16_t d3) {
    return p && mem->rd(p) == d1 && mem->rw(p + 4) == d2 && mem->rw(p + 6) == d3;
}

void markDirty() { g_desk.dirty = true; }

// --------------------------------------------------------------------------------- presentation
static std::vector<uint32_t> g_rgb;

uint32_t g_presentCount = 0;
static void present(bool force) {
    uint64_t now = nowMs();
    if (!force && now - g_lastPresent < 15) return;
    g_presentCount++;
    g_lastPresent = now;
    g_desk.dirty = false;
    int w = g_desk.width, h = g_desk.height;
    g_rgb.resize((size_t)w * h);
    uint32_t lut[256];
    for (int i = 0; i < 256; i++) lut[i] = 0xff000000u | g_desk.palette[i];
    if (g_exclusive && g_primary && g_primary->bits) {
        int sw = std::min(w, g_primary->w), sh = std::min(h, g_primary->h);
        for (int y = 0; y < sh; y++) {
            const uint8_t* s = mem->ptr(g_primary->bits + (uint32_t)(y * g_primary->pitch));
            uint32_t* d = &g_rgb[(size_t)y * w];
            for (int x = 0; x < sw; x++) d[x] = lut[s[x]];
        }
    } else {
        for (size_t i = 0; i < g_rgb.size() && i < g_desk.screen.size(); i++) g_rgb[i] = lut[g_desk.screen[i]];
    }
    host::present(g_rgb.data(), w, h);
}

void presentIfDirty() {
    if (g_desk.dirty) present(false);
}

static void setHardwarePalette(DDPalette* p, int start, int count) {
    for (int i = start; i < start + count && i < 256; i++)
        g_desk.palette[i] = ((uint32_t)p->e[i][0] << 16) | ((uint32_t)p->e[i][1] << 8) | p->e[i][2];
    markDirty();
}

// --------------------------------------------------------------------------------- surfaces
static void fillDesc(DDSurface* s, uint32_t d) {
    uint32_t size = mem->rd(d);
    if (size < 108) size = 108;
    memset(mem->ptr(d), 0, 108);
    mem->wd(d + 0, 108);
    mem->wd(d + 4, 0x1 | 0x2 | 0x4 | 0x8 | 0x1000 | (s->back ? 0x20 : 0));
    mem->wd(d + 8, (uint32_t)s->h);
    mem->wd(d + 12, (uint32_t)s->w);
    mem->wd(d + 16, (uint32_t)s->pitch);
    mem->wd(d + 20, s->back ? 1 : 0);
    mem->wd(d + 36, s->bits);
    if (s->hasSrcKey) { mem->wd(d + 64, s->srcKeyLo); mem->wd(d + 68, s->srcKeyHi); }
    mem->wd(d + 72, 32);    // DDPIXELFORMAT.dwSize
    mem->wd(d + 76, 0x20 | 0x40);  // PALETTEINDEXED8 | RGB
    mem->wd(d + 84, 8);
    mem->wd(d + 104, s->caps);
}

static DDSurface* newSurface(int w, int h, uint32_t caps) {
    auto* s = new DDSurface;
    s->w = w;
    s->h = h;
    s->pitch = (w + 3) & ~3;
    s->caps = caps;
    s->bits = alloc((uint32_t)(s->pitch * h) + 16);
    s->iface = alloc(8);
    mem->wd(s->iface, g_vtSurf);
    g_surfaces[s->iface] = s;
    return s;
}

static void releaseSurface(DDSurface* s) {
    if (s->back) { releaseSurface(s->back); s->back = nullptr; }
    g_surfaces.erase(s->iface);
    if (g_primary == s) g_primary = nullptr;
    free(s->bits);
    free(s->iface);
    delete s;
}

struct Rect { int l, t, r, b; };
static Rect readRect(uint32_t p, DDSurface* s) {
    if (!p) return {0, 0, s->w, s->h};
    return {(int)mem->rd(p), (int)mem->rd(p + 4), (int)mem->rd(p + 8), (int)mem->rd(p + 12)};
}

static uint32_t blit(DDSurface* d, Rect dr, DDSurface* s, Rect sr, bool srcKey, bool fill, uint8_t fillColor) {
    if (fill) {
        for (int y = std::max(0, dr.t); y < std::min(d->h, dr.b); y++) {
            int x0 = std::max(0, dr.l), x1 = std::min(d->w, dr.r);
            if (x1 > x0) memset(mem->ptr(d->bits + (uint32_t)(y * d->pitch + x0)), fillColor, (size_t)(x1 - x0));
        }
    } else if (s) {
        int dw = dr.r - dr.l, dh = dr.b - dr.t, sw = sr.r - sr.l, sh = sr.b - sr.t;
        if (dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0) return DD_OK;
        uint8_t keyLo = (uint8_t)s->srcKeyLo, keyHi = (uint8_t)s->srcKeyHi;
        std::vector<uint8_t> tmp;
        bool overlap = s == d;
        for (int y = 0; y < dh; y++) {
            int ty = dr.t + y, fy = sr.t + (int)((int64_t)y * sh / dh);
            if (ty < 0 || ty >= d->h || fy < 0 || fy >= s->h) continue;
            const uint8_t* src = mem->ptr(s->bits + (uint32_t)(fy * s->pitch));
            if (overlap) { tmp.assign(src, src + s->pitch); src = tmp.data(); }
            uint8_t* dst = mem->ptr(d->bits + (uint32_t)(ty * d->pitch));
            for (int x = 0; x < dw; x++) {
                int tx = dr.l + x, fx = sr.l + (int)((int64_t)x * sw / dw);
                if (tx < 0 || tx >= d->w || fx < 0 || fx >= s->w) continue;
                uint8_t v = src[fx];
                if (srcKey && v >= keyLo && v <= keyHi) continue;
                dst[tx] = v;
            }
        }
    }
    if (d->primary || (d->front && d->front->primary && false)) markDirty();
    return DD_OK;
}

// --------------------------------------------------------------------------------- vtables
static uint32_t makeVtable(const std::string& name, const std::vector<std::pair<int, ApiFn>>& methods) {
    uint32_t vt = alloc((uint32_t)methods.size() * 4);
    for (size_t i = 0; i < methods.size(); i++)
        mem->wd(vt + 4 * (uint32_t)i, defineThunk(name + "#" + std::to_string(i), methods[i].first, methods[i].second));
    return vt;
}

static ApiFn notImpl(const char* what) {
    return [what](Call&) -> uint32_t { log("DirectDraw: %s not implemented", what); return DDERR_UNSUPPORTED; };
}
static ApiFn ok() { return [](Call&) -> uint32_t { return DD_OK; }; }

static uint32_t createDD() {
    if (!g_dd) {
        g_dd = new DDraw;
        g_dd->iface1 = alloc(8);
        mem->wd(g_dd->iface1, g_vtDD1);
        g_dd->iface2 = alloc(8);
        mem->wd(g_dd->iface2, g_vtDD2);
    } else g_dd->refs++;
    return g_dd->iface1;
}

static uint32_t enumModes(uint32_t ctx, uint32_t cb) {
    static const int modes[][2] = {{320, 200}, {320, 240}, {512, 384}, {640, 400}, {640, 480}, {800, 600}, {1024, 768}};
    uint32_t d = alloc(108);
    for (auto& m : modes) {
        DDSurface tmp;
        tmp.w = m[0];
        tmp.h = m[1];
        tmp.pitch = m[0];
        fillDesc(&tmp, d);
        mem->wd(d + 4, 0x2 | 0x4 | 0x8 | 0x1000 | 0x40000);  // + REFRESHRATE
        mem->wd(d + 24, 60);
        mem->wd(d + 104, 0);
        if (cpu->call(cb, {d, ctx}) == 0) break;
    }
    free(d);
    return DD_OK;
}

static uint32_t createSurface(Call& c, uint32_t descArg, uint32_t outArg) {
    uint32_t d = c.a(descArg);
    uint32_t flags = mem->rd(d + 4), caps = mem->rd(d + 104);
    int w, h;
    if (caps & 0x200) { w = g_desk.width; h = g_desk.height; }  // PRIMARYSURFACE
    else {
        if (!(flags & 0x2) || !(flags & 0x4)) return DDERR_INVALIDPARAMS;
        w = (int)mem->rd(d + 12);
        h = (int)mem->rd(d + 8);
    }
    DDSurface* s = newSurface(w, h, caps | 0x8000 | (caps & 0x200 ? 0x4000 : 0x800));
    if (caps & 0x200) {
        s->primary = true;
        g_primary = s;
        if ((flags & 0x20) && mem->rd(d + 20) >= 1) {
            s->caps |= 0x20;  // FRONTBUFFER
            DDSurface* b = newSurface(w, h, 0x4 | 0x10 | 0x8 | 0x4000);  // BACKBUFFER | FLIP | COMPLEX
            b->front = s;
            s->back = b;
        }
    }
    if (flags & 0x10000) {  // DDSD_CKSRCBLT
        s->hasSrcKey = true;
        s->srcKeyLo = mem->rd(d + 64);
        s->srcKeyHi = mem->rd(d + 68);
    }
    log("DirectDraw: CreateSurface %dx%d caps %08x%s -> %08x (bits %08x)", w, h, caps, s->back ? " with back buffer" : "", s->iface, s->bits);
    mem->wd(c.a(outArg), s->iface);
    markDirty();
    return DD_OK;
}

void registerDdraw() {
    // ---------------------------------------------------------------- IDirectDraw / IDirectDraw2
    auto ddMethods = [](bool v2) {
        std::vector<std::pair<int, ApiFn>> m = {
            {3, [](Call& c) -> uint32_t {  // QueryInterface
                 uint32_t iid = c.a(1);
                 if (guidIs(iid, 0xB3A6F3E0, 0x2B43, 0x11CF)) { g_dd->refs++; mem->wd(c.a(2), g_dd->iface2); return DD_OK; }
                 if (guidIs(iid, 0x6C14DB80, 0xA733, 0x11CE) || guidIs(iid, 0, 0, 0)) { g_dd->refs++; mem->wd(c.a(2), g_dd->iface1); return DD_OK; }
                 log("DirectDraw: QueryInterface for unsupported interface %08x", mem->rd(iid));
                 mem->wd(c.a(2), 0);
                 return E_NOINTERFACE;
             }},
            {1, [](Call&) -> uint32_t { return ++g_dd->refs; }},  // AddRef
            {1, [](Call&) -> uint32_t { return g_dd->refs > 1 ? --g_dd->refs : 0; }},  // Release
            {1, ok()},  // Compact
            {4, [](Call& c) -> uint32_t {  // CreateClipper
                 uint32_t cl = alloc(16);
                 mem->wd(cl, g_vtClip);
                 mem->wd(c.a(2), cl);
                 return DD_OK;
             }},
            {5, [](Call& c) -> uint32_t {  // CreatePalette(flags, entries, out, outer)
                 auto* p = new DDPalette;
                 p->iface = alloc(8);
                 mem->wd(p->iface, g_vtPal);
                 int n = (c.a(1) & 0x4) ? 256 : (c.a(1) & 0x2) ? 16 : (c.a(1) & 0x1) ? 4 : 256;
                 if (c.a(2)) mem->read(c.a(2), p->e, (uint32_t)n * 4);
                 g_palettes[p->iface] = p;
                 mem->wd(c.a(3), p->iface);
                 return DD_OK;
             }},
            {4, [](Call& c) -> uint32_t { return createSurface(c, 1, 2); }},  // CreateSurface
            {3, notImpl("DuplicateSurface")},
            {5, [](Call& c) -> uint32_t { return enumModes(c.a(3), c.a(4)); }},  // EnumDisplayModes(flags, desc, ctx, cb)
            {5, notImpl("EnumSurfaces")},
            {1, ok()},  // FlipToGDISurface
            {3, [](Call& c) -> uint32_t {  // GetCaps(driver, hel)
                 for (int k = 1; k <= 2; k++) {
                     uint32_t p = c.a(k);
                     if (!p) continue;
                     uint32_t size = mem->rd(p);
                     if (size < 8 || size > 0x200) size = 0x13c;
                     memset(mem->ptr(p), 0, size);
                     mem->wd(p, size);
                     mem->wd(p + 4, 0x40 | 0x8000 | 0x04000000);  // BLT | PALETTE | BLTCOLORFILL
                     mem->wd(p + 12, 0x200);                        // CKEYCAPS: SRCBLT
                     mem->wd(p + 24, 0x4 | 0x40);                   // PALCAPS: 8BIT | PRIMARYSURFACE
                     if (k == 1) { mem->wd(p + 60, 8u << 20); mem->wd(p + 64, 6u << 20); }
                     if (size >= 108) mem->wd(p + 104, 0x200 | 0x10 | 0x40 | 0x4000 | 0x8000 | 0x4 | 0x20);
                 }
                 return DD_OK;
             }},
            {2, [](Call& c) -> uint32_t {  // GetDisplayMode
                 DDSurface tmp;
                 tmp.w = g_desk.width; tmp.h = g_desk.height; tmp.pitch = g_desk.width;
                 fillDesc(&tmp, c.a(1));
                 mem->wd(c.a(1) + 36, 0);
                 return DD_OK;
             }},
            {3, [](Call& c) -> uint32_t { if (c.a(2)) mem->wd(c.a(2), 0); return DD_OK; }},  // GetFourCCCodes
            {2, [](Call& c) -> uint32_t { mem->wd(c.a(1), g_primary ? g_primary->iface : 0); return g_primary ? DD_OK : DDERR_NOTFOUND; }},
            {2, [](Call& c) -> uint32_t { mem->wd(c.a(1), 60); return DD_OK; }},  // GetMonitorFrequency
            {2, [](Call& c) -> uint32_t {  // GetScanLine
                 uint64_t us = nowMs() * 1000;
                 mem->wd(c.a(1), (uint32_t)((us % 16667) * 525 / 16667));
                 return DD_OK;
             }},
            {2, [](Call& c) -> uint32_t {  // GetVerticalBlankStatus
                 uint64_t us = nowMs() * 1000;
                 mem->wd(c.a(1), (us % 16667) > 15200 ? 1 : 0);
                 return DD_OK;
             }},
            {2, [](Call&) -> uint32_t { return DDERR_ALREADYINITIALIZED; }},  // Initialize
            {1, [](Call&) -> uint32_t { g_exclusive = false; markDirty(); return DD_OK; }},  // RestoreDisplayMode
            {3, [](Call& c) -> uint32_t {  // SetCooperativeLevel(hwnd, flags)
                 g_dd->hwnd = c.a(1);
                 g_dd->coop = c.a(2);
                 g_exclusive = (c.a(2) & 0x10) != 0;
                 log("DirectDraw: SetCooperativeLevel(%x, %x)", c.a(1), c.a(2));
                 return DD_OK;
             }},
        };
        if (v2) {
            m.push_back({6, [](Call& c) -> uint32_t {
                              log("DirectDraw: SetDisplayMode(%d, %d, %d)", c.a(1), c.a(2), c.a(3));
                              if (c.a(3) != 8) return DDERR_UNSUPPORTED;
                              g_desk.width = (int)c.a(1); g_desk.height = (int)c.a(2); g_desk.bpp = 8;
                              g_desk.screen.assign((size_t)g_desk.width * g_desk.height, 0);
                              markDirty();
                              return DD_OK;
                          }});
        } else {
            m.push_back({4, [](Call& c) -> uint32_t {
                              log("DirectDraw: SetDisplayMode(%d, %d, %d)", c.a(1), c.a(2), c.a(3));
                              if (c.a(3) != 8) return DDERR_UNSUPPORTED;
                              g_desk.width = (int)c.a(1); g_desk.height = (int)c.a(2); g_desk.bpp = 8;
                              g_desk.screen.assign((size_t)g_desk.width * g_desk.height, 0);
                              markDirty();
                              return DD_OK;
                          }});
        }
        m.push_back({3, [](Call&) -> uint32_t {  // WaitForVerticalBlank
                         uint64_t now = nowMs();
                         uint64_t next = (now / 16 + 1) * 16;  // ~60 Hz
                         presentIfDirty();
                         while (nowMs() < next) host::wait(1);
                         return DD_OK;
                     }});
        if (v2) m.push_back({4, [](Call& c) -> uint32_t {  // GetAvailableVidMem
                                 if (c.a(2)) mem->wd(c.a(2), 8u << 20);
                                 if (c.a(3)) mem->wd(c.a(3), 6u << 20);
                                 return DD_OK;
                             }});
        return m;
    };
    g_vtDD1 = makeVtable("IDirectDraw", ddMethods(false));
    g_vtDD2 = makeVtable("IDirectDraw2", ddMethods(true));

    // ---------------------------------------------------------------- IDirectDrawSurface(1,2,3)
    std::vector<std::pair<int, ApiFn>> sm = {
        {3, [](Call& c) -> uint32_t {  // QueryInterface: v1/v2/v3 share one vtable
             uint32_t iid = c.a(1);
             if (guidIs(iid, 0x6C14DB81, 0xA733, 0x11CE) || guidIs(iid, 0x57805885, 0x6eec, 0x11cf) || guidIs(iid, 0xDA044E00, 0x69B2, 0x11D0)) {
                 if (auto* s = surf(c.a(0))) s->refs++;
                 mem->wd(c.a(2), c.a(0));
                 return DD_OK;
             }
             mem->wd(c.a(2), 0);
             return E_NOINTERFACE;
         }},
        {1, [](Call& c) -> uint32_t { auto* s = surf(c.a(0)); return s ? ++s->refs : 0; }},
        {1, [](Call& c) -> uint32_t {
             auto* s = surf(c.a(0));
             if (!s) return 0;
             if (--s->refs > 0) return s->refs;
             if (!s->front) releaseSurface(s);  // back buffers die with their front
             return 0;
         }},
        {2, notImpl("AddAttachedSurface")},
        {2, notImpl("AddOverlayDirtyRect")},
        {6, [](Call& c) -> uint32_t {  // Blt(dstRect, src, srcRect, flags, fx)
             auto* d = surf(c.a(0));
             if (!d) return DDERR_INVALIDPARAMS;
             uint32_t flags = c.a(4);
             Rect dr = readRect(c.a(1), d);
             if (flags & 0x400) return blit(d, dr, nullptr, dr, false, true, (uint8_t)mem->rd(c.a(5) + 80));  // COLORFILL
             auto* s = surf(c.a(2));
             if (!s) return DDERR_INVALIDPARAMS;
             return blit(d, dr, s, readRect(c.a(3), s), (flags & 0x8000) != 0, false, 0);
         }},
        {4, notImpl("BltBatch")},
        {6, [](Call& c) -> uint32_t {  // BltFast(x, y, src, srcRect, trans)
             auto* d = surf(c.a(0));
             auto* s = surf(c.a(3));
             if (!d || !s) return DDERR_INVALIDPARAMS;
             Rect sr = readRect(c.a(4), s);
             int x = (int)c.a(1), y = (int)c.a(2);
             return blit(d, {x, y, x + sr.r - sr.l, y + sr.b - sr.t}, s, sr, (c.a(5) & 1) != 0, false, 0);
         }},
        {3, notImpl("DeleteAttachedSurface")},
        {3, notImpl("EnumAttachedSurfaces")},
        {4, notImpl("EnumOverlayZOrders")},
        {3, [](Call& c) -> uint32_t {  // Flip(target, flags)
             auto* s = surf(c.a(0));
             if (!s || !s->back) return DDERR_NOTFOUND;
             std::swap(s->bits, s->back->bits);
             present(true);
             return DD_OK;
         }},
        {3, [](Call& c) -> uint32_t {  // GetAttachedSurface(caps, out)
             auto* s = surf(c.a(0));
             if (!s || !s->back) { mem->wd(c.a(2), 0); return DDERR_NOTFOUND; }
             s->back->refs++;
             mem->wd(c.a(2), s->back->iface);
             return DD_OK;
         }},
        {2, ok()},  // GetBltStatus
        {2, [](Call& c) -> uint32_t { auto* s = surf(c.a(0)); mem->wd(c.a(1), s ? s->caps : 0); return DD_OK; }},
        {2, [](Call& c) -> uint32_t { auto* s = surf(c.a(0)); mem->wd(c.a(1), s ? s->clipper : 0); return s && s->clipper ? DD_OK : DDERR_NOCLIPPERATTACHED; }},
        {3, [](Call& c) -> uint32_t {  // GetColorKey
             auto* s = surf(c.a(0));
             if (!s || !s->hasSrcKey) return DDERR_NOCOLORKEY;
             mem->wd(c.a(2), s->srcKeyLo);
             mem->wd(c.a(2) + 4, s->srcKeyHi);
             return DD_OK;
         }},
        {2, notImpl("GetDC")},
        {2, ok()},  // GetFlipStatus
        {3, notImpl("GetOverlayPosition")},
        {2, [](Call& c) -> uint32_t {
             auto* s = surf(c.a(0));
             if (!s || !s->palette) return DDERR_NOPALETTEATTACHED;
             s->palette->refs++;
             mem->wd(c.a(1), s->palette->iface);
             return DD_OK;
         }},
        {2, [](Call& c) -> uint32_t {  // GetPixelFormat
             uint32_t p = c.a(1);
             memset(mem->ptr(p), 0, 32);
             mem->wd(p, 32);
             mem->wd(p + 4, 0x20 | 0x40);
             mem->wd(p + 12, 8);
             return DD_OK;
         }},
        {2, [](Call& c) -> uint32_t { auto* s = surf(c.a(0)); if (!s) return DDERR_INVALIDPARAMS; fillDesc(s, c.a(1)); return DD_OK; }},
        {3, [](Call&) -> uint32_t { return DDERR_ALREADYINITIALIZED; }},
        {1, ok()},  // IsLost
        {5, [](Call& c) -> uint32_t {  // Lock(rect, desc, flags, event)
             auto* s = surf(c.a(0));
             if (!s) return DDERR_INVALIDPARAMS;
             fillDesc(s, c.a(2));
             if (c.a(1)) {
                 Rect r = readRect(c.a(1), s);
                 mem->wd(c.a(2) + 36, s->bits + (uint32_t)(r.t * s->pitch + r.l));
             }
             s->locks++;
             return DD_OK;
         }},
        {2, notImpl("ReleaseDC")},
        {1, ok()},  // Restore
        {2, [](Call& c) -> uint32_t { auto* s = surf(c.a(0)); if (s) s->clipper = c.a(1); return DD_OK; }},
        {3, [](Call& c) -> uint32_t {  // SetColorKey(flags, key)
             auto* s = surf(c.a(0));
             if (!s) return DDERR_INVALIDPARAMS;
             if (c.a(1) & 0x8) {  // DDCKEY_SRCBLT
                 s->hasSrcKey = c.a(2) != 0;
                 if (c.a(2)) { s->srcKeyLo = mem->rd(c.a(2)); s->srcKeyHi = mem->rd(c.a(2) + 4); }
             } else if (c.a(1) & 0x2) {
                 s->hasDstKey = c.a(2) != 0;
                 if (c.a(2)) { s->dstKeyLo = mem->rd(c.a(2)); s->dstKeyHi = mem->rd(c.a(2) + 4); }
             }
             return DD_OK;
         }},
        {3, notImpl("SetOverlayPosition")},
        {2, [](Call& c) -> uint32_t {  // SetPalette
             auto* s = surf(c.a(0));
             if (!s) return DDERR_INVALIDPARAMS;
             auto it = g_palettes.find(c.a(1));
             s->palette = it == g_palettes.end() ? nullptr : it->second;
             if (s->palette) s->palette->refs++;
             if (s->primary && s->palette) setHardwarePalette(s->palette, 0, 256);
             return DD_OK;
         }},
        {2, [](Call& c) -> uint32_t {  // Unlock
             auto* s = surf(c.a(0));
             if (!s) return DDERR_INVALIDPARAMS;
             if (s->locks > 0) s->locks--;
             if (s->primary) markDirty();
             return DD_OK;
         }},
        {6, notImpl("UpdateOverlay")},
        {2, notImpl("UpdateOverlayDisplay")},
        {3, notImpl("UpdateOverlayZOrder")},
        // IDirectDrawSurface2
        {2, [](Call& c) -> uint32_t { g_dd->refs++; mem->wd(c.a(1), g_dd->iface1); return DD_OK; }},  // GetDDInterface
        {2, ok()},  // PageLock
        {2, ok()},  // PageUnlock
        // IDirectDrawSurface3
        {3, notImpl("SetSurfaceDesc")},
    };
    g_vtSurf = makeVtable("IDirectDrawSurface", sm);

    // ---------------------------------------------------------------- IDirectDrawPalette
    auto pal = [](uint32_t p) -> DDPalette* {
        auto it = g_palettes.find(p);
        return it == g_palettes.end() ? nullptr : it->second;
    };
    g_vtPal = makeVtable("IDirectDrawPalette", {
        {3, [](Call& c) -> uint32_t { mem->wd(c.a(2), c.a(0)); return DD_OK; }},
        {1, [pal](Call& c) -> uint32_t { auto* p = pal(c.a(0)); return p ? ++p->refs : 0; }},
        {1, [pal](Call& c) -> uint32_t { auto* p = pal(c.a(0)); return p && p->refs > 1 ? --p->refs : 0; }},
        {2, [](Call& c) -> uint32_t { mem->wd(c.a(1), 0x4); return DD_OK; }},  // GetCaps: 8BIT
        {5, [pal](Call& c) -> uint32_t {  // GetEntries(flags, start, count, out)
             auto* p = pal(c.a(0));
             if (!p) return DDERR_INVALIDPARAMS;
             uint32_t start = c.a(2), n = std::min<uint32_t>(c.a(3), 256 - std::min<uint32_t>(start, 256));
             mem->write(c.a(4), p->e[start], n * 4);
             return DD_OK;
         }},
        {4, [](Call&) -> uint32_t { return DDERR_ALREADYINITIALIZED; }},
        {5, [pal](Call& c) -> uint32_t {  // SetEntries(flags, start, count, entries)
             auto* p = pal(c.a(0));
             if (!p) return DDERR_INVALIDPARAMS;
             uint32_t start = std::min<uint32_t>(c.a(2), 256), n = std::min<uint32_t>(c.a(3), 256 - start);
             mem->read(c.a(4), p->e[start], n * 4);
             if (g_primary && g_primary->palette == p) setHardwarePalette(p, (int)start, (int)n);
             return DD_OK;
         }},
    });

    // ---------------------------------------------------------------- IDirectDrawClipper
    g_vtClip = makeVtable("IDirectDrawClipper", {
        {3, [](Call& c) -> uint32_t { mem->wd(c.a(2), c.a(0)); return DD_OK; }},
        {1, [](Call&) -> uint32_t { return 1; }},
        {1, [](Call&) -> uint32_t { return 0; }},
        {4, notImpl("GetClipList")},
        {2, [](Call& c) -> uint32_t { mem->wd(c.a(1), mem->rd(c.a(0) + 4)); return DD_OK; }},
        {3, ok()},
        {2, [](Call& c) -> uint32_t { mem->wd(c.a(1), 0); return DD_OK; }},
        {3, ok()},
        {3, [](Call& c) -> uint32_t { mem->wd(c.a(0) + 4, c.a(2)); return DD_OK; }},
    });

    defineApi("ddraw.dll", "DirectDrawCreate", 3, [](Call& c) -> uint32_t {
        mem->wd(c.a(1), createDD());
        log("DirectDrawCreate -> %08x", g_dd->iface1);
        return DD_OK;
    });
    defineApi("ddraw.dll", "DirectDrawCreateClipper", 3, [](Call& c) -> uint32_t {
        uint32_t cl = alloc(16);
        mem->wd(cl, g_vtClip);
        mem->wd(c.a(1), cl);
        return DD_OK;
    });
    defineApi("ddraw.dll", "DirectDrawEnumerateA", 2, [](Call& c) -> uint32_t {
        uint32_t desc = allocString("Primary Display Driver"), name = allocString("display");
        cpu->call(c.a(0), {0, desc, name, c.a(1)});
        free(desc);
        free(name);
        return DD_OK;
    });
}

}  // namespace emu

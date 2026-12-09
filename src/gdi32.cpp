// GDI32: an 8-bit palettized desktop with DCs, bitmaps, DIB sections and palettes.
#include <algorithm>

#include "emu.h"
#include "user.h"

namespace emu {

struct BitmapObj : Object {
    int w = 0, h = 0, bpp = 8;
    uint32_t bits = 0;  // guest address of the pixels (bottom-up for DIBs unless topDown)
    int pitch = 0;
    bool topDown = false;
    uint32_t colors[256] = {};  // 0x00RRGGBB
};
struct PaletteObj : Object {
    uint32_t entries[256] = {};  // PALETTEENTRY as stored: r | g<<8 | b<<16 | flags<<24
    int count = 0;
};
struct DCObj : Object {
    uint32_t hwnd = 0;      // window DC if non-zero (or the desktop DC)
    bool isWindow = false;
    uint32_t bitmap = 0;    // selected bitmap (memory DC)
    uint32_t palette = 0;
    int stretchMode = 1;
};
struct StockObj : Object {};

static uint32_t g_defaultPalette = 0, g_stockBitmap = 0;

uint32_t windowDC(uint32_t hwnd) {
    auto dc = std::make_shared<DCObj>();
    dc->hwnd = hwnd;
    dc->isWindow = true;
    dc->palette = g_defaultPalette;
    return addHandle(dc, HType::DC);
}

static void setSystemColors() {
    // the 20 static Windows colours
    static const uint32_t sys[20] = {0x000000, 0x800000, 0x008000, 0x808000, 0x000080, 0x800080, 0x008080, 0xc0c0c0,
                                     0xc0dcc0, 0xa6caf0, 0xfffbf0, 0xa0a0a4, 0x808080, 0xff0000, 0x00ff00, 0xffff00,
                                     0x0000ff, 0xff00ff, 0x00ffff, 0xffffff};
    for (int i = 0; i < 10; i++) g_desk.palette[i] = sys[i];
    for (int i = 0; i < 10; i++) g_desk.palette[246 + i] = sys[10 + i];
}

// Reads a pixel from a bitmap as an 8-bit index (only 8-bit bitmaps are used by the game).
static uint8_t* bitmapRow(BitmapObj& b, int y) {
    int row = b.topDown ? y : (b.h - 1 - y);
    return mem->ptr(b.bits + (uint32_t)(row * b.pitch));
}

static bool surfaceOf(uint32_t hdc, std::function<uint8_t*(int)>& row, int& w, int& h) {
    auto dc = handleAs<DCObj>(hdc);
    if (!dc) return false;
    if (dc->isWindow) {
        w = g_desk.width;
        h = g_desk.height;
        row = [](int y) { return &g_desk.screen[(size_t)y * g_desk.width]; };
        return true;
    }
    auto bm = handleAs<BitmapObj>(dc->bitmap);
    if (!bm || !bm->bits || bm->bpp != 8) return false;
    w = bm->w;
    h = bm->h;
    BitmapObj* p = bm.get();
    row = [p](int y) { return bitmapRow(*p, y); };
    return true;
}

static uint32_t stretch(uint32_t dst, int dx, int dy, int dw, int dh, uint32_t src, int sx, int sy, int sw, int sh, uint32_t rop) {
    std::function<uint8_t*(int)> drow, srow;
    int DW, DH, SW, SH;
    if (!surfaceOf(dst, drow, DW, DH)) return 0;
    if (rop == 0x00000042 || rop == 0x00ff0062) {  // BLACKNESS / WHITENESS
        uint8_t v = rop == 0x42 ? 0 : 255;
        for (int y = std::max(0, dy); y < std::min(DH, dy + dh); y++)
            for (int x = std::max(0, dx); x < std::min(DW, dx + dw); x++) drow(y)[x] = v;
    } else {
        if (!surfaceOf(src, srow, SW, SH)) return 0;
        if (!dw || !dh || !sw || !sh) return 1;
        for (int y = 0; y < std::abs(dh); y++) {
            int ty = dy + y;
            if (ty < 0 || ty >= DH) continue;
            int fy = sy + (int)((int64_t)y * sh / dh);
            if (fy < 0 || fy >= SH) continue;
            uint8_t* d = drow(ty);
            uint8_t* s = srow(fy);
            for (int x = 0; x < std::abs(dw); x++) {
                int tx = dx + x;
                int fx = sx + (int)((int64_t)x * sw / dw);
                if (tx < 0 || tx >= DW || fx < 0 || fx >= SW) continue;
                d[tx] = s[fx];
            }
        }
    }
    auto dc = handleAs<DCObj>(dst);
    if (dc && dc->isWindow) markDirty();
    return 1;
}

static uint32_t makeBitmap(int w, int h, int bpp, bool topDown, uint32_t* bitsOut) {
    auto b = std::make_shared<BitmapObj>();
    b->w = w;
    b->h = std::abs(h);
    b->bpp = bpp;
    b->topDown = topDown;
    b->pitch = ((w * bpp + 31) / 32) * 4;
    b->bits = alloc((uint32_t)(b->pitch * b->h) + 4);
    for (int i = 0; i < 256; i++) b->colors[i] = g_desk.palette[i];
    if (bitsOut) *bitsOut = b->bits;
    return addHandle(b, HType::Bitmap);
}

void registerGdi32() {
    const std::string G = "GDI32.dll";
    setSystemColors();
    g_desk.screen.assign((size_t)g_desk.width * g_desk.height, 0);
    {
        auto p = std::make_shared<PaletteObj>();
        p->count = 20;
        for (int i = 0; i < 10; i++) {
            uint32_t c = g_desk.palette[i];
            p->entries[i] = ((c >> 16) & 0xff) | (c & 0xff00) | ((c & 0xff) << 16);
            uint32_t c2 = g_desk.palette[246 + i];
            p->entries[10 + i] = ((c2 >> 16) & 0xff) | (c2 & 0xff00) | ((c2 & 0xff) << 16);
        }
        g_defaultPalette = addHandle(p, HType::Palette);
        g_stockBitmap = makeBitmap(1, 1, 8, false, nullptr);
    }

    defineApi(G, "GetDeviceCaps", 2, [](Call& c) -> uint32_t {
        switch (c.a(1)) {
            case 2: return 0x400;                       // TECHNOLOGY: DT_RASDISPLAY
            case 8: return (uint32_t)g_desk.width;      // HORZRES
            case 10: return (uint32_t)g_desk.height;    // VERTRES
            case 12: return (uint32_t)g_desk.bpp;       // BITSPIXEL
            case 14: return 1;                          // PLANES
            case 24: return 20;                         // NUMCOLORS
            case 38: return 0x7e99 | 0x100;             // RASTERCAPS incl. RC_PALETTE
            case 88: case 90: return 96;                // LOGPIXELSX/Y
            case 104: return 256;                       // SIZEPALETTE
            case 106: return 20;                        // NUMRESERVED
            case 108: return 18;                        // COLORRES
        }
        return 0;
    });
    defineApi(G, "GetSystemPaletteUse", 1, [](Call&) -> uint32_t { return 1; });  // SYSPAL_STATIC
    defineApi(G, "GetSystemPaletteEntries", 4, [](Call& c) -> uint32_t {
        uint32_t start = c.a(1), n = c.a(2), out = c.a(3);
        if (!out) return 256;
        for (uint32_t i = 0; i < n && start + i < 256; i++) {
            uint32_t col = g_desk.palette[start + i];
            mem->wb(out + 4 * i, (uint8_t)(col >> 16));
            mem->wb(out + 4 * i + 1, (uint8_t)(col >> 8));
            mem->wb(out + 4 * i + 2, (uint8_t)col);
            mem->wb(out + 4 * i + 3, 0);
        }
        return n;
    });
    defineApi(G, "CreatePalette", 1, [](Call& c) -> uint32_t {
        auto p = std::make_shared<PaletteObj>();
        p->count = std::min<int>(256, mem->rw(c.a(0) + 2));
        for (int i = 0; i < p->count; i++) p->entries[i] = mem->rd(c.a(0) + 4 + 4 * i);
        return addHandle(p, HType::Palette);
    });
    defineApi(G, "SelectPalette", 3, [](Call& c) -> uint32_t {
        auto dc = handleAs<DCObj>(c.a(0));
        if (!dc) return 0;
        uint32_t old = dc->palette;
        dc->palette = c.a(1);
        return old;
    });
    defineApi(G, "RealizePalette", 1, [](Call& c) -> uint32_t {
        auto dc = handleAs<DCObj>(c.a(0));
        if (!dc || !dc->isWindow) return 0;
        auto p = handleAs<PaletteObj>(dc->palette);
        if (!p || dc->palette == g_defaultPalette) return 0;
        // foreground palette: entries map 1:1 into the non-static part of the hardware palette
        for (int i = 0; i < p->count; i++) {
            uint32_t e = p->entries[i];
            bool nocollapse = (e >> 24) & 4;
            (void)nocollapse;
            if (i >= 10 && i < 246) g_desk.palette[i] = ((e & 0xff) << 16) | (e & 0xff00) | ((e >> 16) & 0xff);
        }
        markDirty();
        return (uint32_t)p->count;
    });
    defineApi(G, "UnrealizeObject", 1, [](Call&) -> uint32_t { return 1; });
    defineApi(G, "GetStockObject", 1, [](Call& c) -> uint32_t {
        if (c.a(0) == 15) return g_defaultPalette;  // DEFAULT_PALETTE
        static std::map<uint32_t, uint32_t> stock;
        auto& h = stock[c.a(0)];
        if (!h) h = addHandle(std::make_shared<StockObj>(), HType::Other);
        return h;
    });
    defineApi(G, "SetStretchBltMode", 2, [](Call& c) -> uint32_t {
        auto dc = handleAs<DCObj>(c.a(0));
        if (!dc) return 0;
        int o = dc->stretchMode;
        dc->stretchMode = (int)c.a(1);
        return (uint32_t)o;
    });
    defineApi(G, "CreateCompatibleDC", 1, [](Call&) -> uint32_t {
        auto dc = std::make_shared<DCObj>();
        dc->bitmap = g_stockBitmap;
        dc->palette = g_defaultPalette;
        return addHandle(dc, HType::DC);
    });
    defineApi(G, "DeleteDC", 1, [](Call& c) -> uint32_t { closeHandle(c.a(0)); return 1; });
    defineApi(G, "CreateCompatibleBitmap", 3, [](Call& c) -> uint32_t { return makeBitmap(c.i(1), c.i(2), 8, true, nullptr); });
    defineApi(G, "SelectObject", 2, [](Call& c) -> uint32_t {
        auto dc = handleAs<DCObj>(c.a(0));
        if (!dc) return 0;
        if (handleAs<BitmapObj>(c.a(1))) {
            uint32_t o = dc->bitmap;
            dc->bitmap = c.a(1);
            return o ? o : g_stockBitmap;
        }
        return 1;
    });
    defineApi(G, "DeleteObject", 1, [](Call& c) -> uint32_t {
        auto b = handleAs<BitmapObj>(c.a(0));
        if (b && b->bits && c.a(0) != g_stockBitmap) free(b->bits);
        if (c.a(0) != g_defaultPalette && c.a(0) != g_stockBitmap) closeHandle(c.a(0));
        return 1;
    });
    defineApi(G, "CreateDIBSection", 6, [](Call& c) -> uint32_t {
        uint32_t bmi = c.a(1);
        int w = (int)mem->rd(bmi + 4), h = (int)mem->rd(bmi + 8), bpp = mem->rw(bmi + 14);
        uint32_t bits = 0;
        uint32_t hb = makeBitmap(w, h, bpp, h < 0, &bits);
        auto b = handleAs<BitmapObj>(hb);
        uint32_t ncol = mem->rd(bmi + 32);
        if (bpp <= 8) {
            if (!ncol) ncol = 1u << bpp;
            for (uint32_t i = 0; i < ncol && i < 256; i++) {
                if (c.a(2) == 0) {
                    uint32_t q = mem->rd(bmi + 40 + 4 * i);
                    b->colors[i] = q & 0xffffff;
                }
            }
        }
        if (c.a(3)) mem->wd(c.a(3), bits);
        return hb;
    });
    defineApi(G, "SetDIBColorTable", 4, [](Call& c) -> uint32_t {
        auto dc = handleAs<DCObj>(c.a(0));
        if (!dc) return 0;
        auto b = handleAs<BitmapObj>(dc->bitmap);
        if (!b) return 0;
        uint32_t start = c.a(1), n = c.a(2);
        for (uint32_t i = 0; i < n && start + i < 256; i++) b->colors[start + i] = mem->rd(c.a(3) + 4 * i) & 0xffffff;
        return n;
    });
    defineApi(G, "GetDIBits", 7, [](Call& c) -> uint32_t {
        auto b = handleAs<BitmapObj>(c.a(1));
        uint32_t bmi = c.a(5);
        if (!b) return 0;
        if (mem->rd(bmi + 0) >= 40 && !c.a(4)) {
            mem->wd(bmi + 4, (uint32_t)b->w);
            mem->wd(bmi + 8, (uint32_t)b->h);
            mem->ww(bmi + 12, 1);
            mem->ww(bmi + 14, (uint16_t)b->bpp);
            mem->wd(bmi + 16, 0);
            mem->wd(bmi + 20, (uint32_t)(b->pitch * b->h));
            mem->wd(bmi + 32, 0);
        }
        // colour table
        if (b->bpp <= 8 && mem->rw(bmi + 14) <= 8)
            for (int i = 0; i < 256; i++) mem->wd(bmi + 40 + 4 * i, b->colors[i]);
        if (c.a(4)) {
            uint32_t start = c.a(2), lines = c.a(3);
            for (uint32_t y = 0; y < lines && start + y < (uint32_t)b->h; y++) {
                uint32_t srcRow = b->topDown ? (uint32_t)b->h - 1 - (start + y) : start + y;  // DIB rows bottom-up
                mem->write(c.a(4) + y * (uint32_t)b->pitch, mem->ptr(b->bits + srcRow * (uint32_t)b->pitch), (uint32_t)b->pitch);
            }
            return lines;
        }
        return (uint32_t)b->h;
    });
    defineApi(G, "BitBlt", 9, [](Call& c) -> uint32_t {
        return stretch(c.a(0), c.i(1), c.i(2), c.i(3), c.i(4), c.a(5), c.i(6), c.i(7), c.i(3), c.i(4), c.a(8));
    });
    defineApi(G, "StretchBlt", 11, [](Call& c) -> uint32_t {
        return stretch(c.a(0), c.i(1), c.i(2), c.i(3), c.i(4), c.a(5), c.i(6), c.i(7), c.i(8), c.i(9), c.a(10));
    });
}

}  // namespace emu

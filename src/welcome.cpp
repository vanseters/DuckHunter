// First-run screen: asks for the CD image (.cue/.bin or .iso), then copies the game files out of it.
#include <SDL.h>
#include <ft2build.h>
#include FT_FREETYPE_H

#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <thread>
#include <vector>

#include "host.h"
#include "importer.h"

namespace fs = std::filesystem;

namespace fonts {
extern const unsigned char font_YTSans_Regular[];
extern const unsigned int font_YTSans_Regular_len;
extern const unsigned char font_YTSans_Bold[];
extern const unsigned int font_YTSans_Bold_len;
}

namespace {

const int W = 640, H = 480;
std::vector<uint32_t> g_px(W * H);
FT_Library g_ft = nullptr;
FT_Face g_reg = nullptr, g_bold = nullptr;

struct Box {
    int x, y, w, h;
    bool contains(int px, int py) const { return px >= x && px < x + w && py >= y && py < y + h; }
};

uint32_t mix(uint32_t a, uint32_t b, int t) {  // t: 0..255 weight of b
    auto ch = [&](int s) { return (uint32_t)((((a >> s) & 255) * (255 - t) + ((b >> s) & 255) * t) / 255) << s; };
    return 0xff000000u | ch(16) | ch(8) | ch(0);
}

void fill(Box b, uint32_t c) {
    for (int y = std::max(0, b.y); y < std::min(H, b.y + b.h); y++)
        for (int x = std::max(0, b.x); x < std::min(W, b.x + b.w); x++) g_px[(size_t)y * W + x] = c;
}

void frame(Box b, uint32_t c) {
    fill({b.x, b.y, b.w, 1}, c);
    fill({b.x, b.y + b.h - 1, b.w, 1}, c);
    fill({b.x, b.y, 1, b.h}, c);
    fill({b.x + b.w - 1, b.y, 1, b.h}, c);
}

int textWidth(FT_Face f, int size, const std::string& s) {
    FT_Set_Pixel_Sizes(f, 0, (FT_UInt)size);
    int w = 0;
    for (unsigned char ch : s) {
        if (FT_Load_Char(f, ch == 0x85 ? 0x2026 : ch, FT_LOAD_DEFAULT)) continue;
        w += (int)(f->glyph->advance.x >> 6);
    }
    return w;
}

void text(FT_Face f, int size, int x, int baseline, const std::string& s, uint32_t color) {
    FT_Set_Pixel_Sizes(f, 0, (FT_UInt)size);
    for (unsigned char ch : s) {
        if (FT_Load_Char(f, ch == 0x85 ? 0x2026 : ch, FT_LOAD_RENDER)) continue;
        FT_Bitmap& bm = f->glyph->bitmap;
        int gx = x + f->glyph->bitmap_left, gy = baseline - f->glyph->bitmap_top;
        for (unsigned r = 0; r < bm.rows; r++)
            for (unsigned c = 0; c < bm.width; c++) {
                int px = gx + (int)c, py = gy + (int)r;
                if (px < 0 || py < 0 || px >= W || py >= H) continue;
                uint8_t a = bm.buffer[r * (unsigned)bm.pitch + c];
                if (a) g_px[(size_t)py * W + px] = mix(g_px[(size_t)py * W + px], color, a);
            }
        x += (int)(f->glyph->advance.x >> 6);
    }
}

void centered(FT_Face f, int size, int baseline, const std::string& s, uint32_t color) {
    text(f, size, (W - textWidth(f, size, s)) / 2, baseline, s, color);
}

// word-wrapped, centred
int paragraph(FT_Face f, int size, int y, const std::string& s, uint32_t color, int maxW = 560) {
    size_t p = 0;
    while (p < s.size()) {
        size_t nl = s.find('\n', p);
        std::string seg = s.substr(p, nl == std::string::npos ? std::string::npos : nl - p);
        p = nl == std::string::npos ? s.size() : nl + 1;
        while (!seg.empty()) {
            std::string piece = seg;
            while (textWidth(f, size, piece) > maxW) {
                size_t sp = piece.rfind(' ');
                if (sp == std::string::npos) break;
                piece = piece.substr(0, sp);
            }
            centered(f, size, y, piece, color);
            y += size + 6;
            seg = seg.size() > piece.size() ? seg.substr(piece.size() + 1) : "";
        }
    }
    return y;
}

const uint32_t SKY_TOP = 0xff2b3a4a, SKY_LOW = 0xff8a7a5a, MARSH = 0xff4a3a1c, GOLD = 0xffe8c45a, CREAM = 0xfff3ead2,
               INK = 0xff1d1a12, DIM = 0xffc9b98f;

void draw(const std::string& status, float progress, bool busy, Box button, bool hover) {
    // a dawn sky over the marsh
    for (int y = 0; y < H; y++) {
        uint32_t c = y < 300 ? mix(SKY_TOP, SKY_LOW, y * 255 / 300) : mix(MARSH, 0xff2a2010, (y - 300) * 255 / 180);
        for (int x = 0; x < W; x++) g_px[(size_t)y * W + x] = c;
    }
    // cattails along the bottom
    for (int i = 0; i < 70; i++) {
        int x = (i * 97) % W, h = 40 + (i * 53) % 60;
        fill({x, H - h, 2, h}, 0xff2d2210);
        fill({x - 1, H - h - 14, 4, 14}, 0xff5a3a18);
    }
    centered(g_bold, 44, 92, "Browning Duck Hunter", GOLD);
    centered(g_reg, 17, 130, "Oquirrh Productions, 1998", DIM);
    paragraph(g_reg, 17, 182, "Welcome! This runs your original game on today's computers.", CREAM);
    paragraph(g_reg, 17, 212, "To play, choose the image of your Browning Duck Hunter CD: the .cue file of a .cue/.bin pair, or an .iso.", CREAM);
    if (!busy) {
        fill(button, hover ? 0xfff6dc8a : GOLD);
        frame(button, INK);
        centered(g_bold, 19, button.y + button.h / 2 + 7, "Choose CD image\x85", INK);
        centered(g_reg, 15, button.y + button.h + 26, "You can also drag the file onto this window.", DIM);
    } else {
        Box bar{150, 285, 340, 22};
        fill(bar, 0xff3a3020);
        frame(bar, CREAM);
        fill({bar.x + 3, bar.y + 3, (int)((bar.w - 6) * progress), bar.h - 6}, GOLD);
    }
    if (!status.empty()) paragraph(g_reg, 16, 360, status, CREAM);
    centered(g_reg, 13, 466, "Browning Duck Hunter \xa9 1998 Oquirrh Productions. Uses the files from your own CD.", DIM);
}

std::vector<std::string> candidateImages() {
    std::vector<std::string> dirs;
    if (char* b = SDL_GetBasePath()) {
        dirs.push_back(b);
        fs::path p(b);
        for (int i = 0; i < 3 && p.has_parent_path(); i++) { p = p.parent_path(); dirs.push_back(p.string()); }  // next to the .app
        SDL_free(b);
    }
    const char* home = getenv("HOME");
#ifdef _WIN32
    if (!home) home = getenv("USERPROFILE");
#endif
    if (home) for (const char* sub : {"Downloads", "Desktop", "Documents"}) dirs.push_back(std::string(home) + "/" + sub);
    std::vector<std::string> out;
    for (auto& d : dirs) {
        std::error_code ec;
        for (auto& e : fs::directory_iterator(d, ec)) {
            std::string l = e.path().filename().string();
            for (auto& c : l) c = (char)tolower((unsigned char)c);
            if (l.find("duck") == std::string::npos) continue;
            if (l.size() > 4 && (l.substr(l.size() - 4) == ".iso" || l.substr(l.size() - 4) == ".cue")) out.push_back(e.path().string());
        }
    }
    return out;
}

}  // namespace

bool runWelcome(const std::string& dataDir) {
    if (!g_ft && FT_Init_FreeType(&g_ft)) return false;
    FT_New_Memory_Face(g_ft, fonts::font_YTSans_Regular, (FT_Long)fonts::font_YTSans_Regular_len, 0, &g_reg);
    FT_New_Memory_Face(g_ft, fonts::font_YTSans_Bold, (FT_Long)fonts::font_YTSans_Bold_len, 0, &g_bold);
    if (!g_reg || !g_bold) return false;
    host::showCursor(true);
    Box button{220, 250, 200, 40};
    std::string status;
    int mx = 0, my = 0;
    auto doImport = [&](const std::string& path) -> bool {
        std::atomic<float> prog{0};
        std::atomic<bool> fin{false};
        bool ok = false;
        std::string err;
        std::thread t([&] {
            ok = importCD(path, dataDir, [&](float f) { prog = f; }, err);
            fin = true;
        });
        while (!fin) {
            host::Event ev;
            while (host::poll(ev)) {}
            draw("Copying the game files from " + fs::path(path).filename().string() + "\x85", prog, true, button, false);
            host::present(g_px.data(), W, H);
            host::wait(30);
        }
        t.join();
        if (!ok) status = err;
        return ok;
    };
    for (auto& c : candidateImages())
        if (doImport(c)) return true;
    for (;;) {
        host::Event ev;
        while (host::poll(ev)) {
            if (ev.type == host::Event::Quit) return false;
            if (ev.type == host::Event::MouseMove) { mx = ev.x; my = ev.y; }
            if (ev.type == host::Event::Drop && doImport(ev.text)) return true;
            if ((ev.type == host::Event::MouseUp && ev.button == 1 && button.contains(ev.x, ev.y)) ||
                (ev.type == host::Event::KeyDown && ev.vk == 0x0d)) {
                std::string p = host::pickFile("Choose your Browning Duck Hunter CD image");
                if (!p.empty() && doImport(p)) return true;
            }
        }
        draw(status, 0, false, button, button.contains(mx, my));
        host::present(g_px.data(), W, H);
        host::wait(30);
    }
}

// Renders the welcome screen to a BMP (for documentation and testing).
void welcomeShot(const std::string& path, const std::string& status) {
    if (!g_ft) FT_Init_FreeType(&g_ft);
    if (!g_reg) FT_New_Memory_Face(g_ft, fonts::font_YTSans_Regular, (FT_Long)fonts::font_YTSans_Regular_len, 0, &g_reg);
    if (!g_bold) FT_New_Memory_Face(g_ft, fonts::font_YTSans_Bold, (FT_Long)fonts::font_YTSans_Bold_len, 0, &g_bold);
    draw(status, 0.4f, false, {220, 250, 200, 40}, false);
    host::present(g_px.data(), W, H);
    host::saveScreenshot(path);
}

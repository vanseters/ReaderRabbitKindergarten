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

const uint32_t SKY_TOP = 0xff5aa8e0, SKY_LOW = 0xffbfe3f5, GRASS = 0xff5cb84a, RED = 0xffd42a2a, CREAM = 0xfffffbe9,
               INK = 0xff1d1a12, DIM = 0xff2f5d2a, WHITE = 0xffffffff;

void draw(const std::string& status, float progress, bool busy, Box button, bool hover) {
    // a sunny sky over a meadow with autumn trees, as in the game
    for (int y = 0; y < H; y++) {
        uint32_t c = y < 330 ? mix(SKY_TOP, SKY_LOW, y * 255 / 330) : mix(GRASS, 0xff3f8f34, (y - 330) * 255 / 150);
        for (int x = 0; x < W; x++) g_px[(size_t)y * W + x] = c;
    }
    for (int i = 0; i < 4; i++) {  // a few clouds
        int cx = 60 + i * 170 + (i % 2) * 20, cy = 28 + (i % 2) * 8;
        for (int k = 0; k < 3; k++) {
            int r = 11 + (k == 1 ? 6 : 0), ox = cx + (k - 1) * 16;
            for (int y = -r; y <= r; y++)
                for (int x = -r; x <= r; x++)
                    if (x * x + y * y <= r * r && cy + y >= 0 && cy + y < H && ox + x >= 0 && ox + x < W) g_px[(size_t)(cy + y) * W + ox + x] = WHITE;
        }
    }
    for (int i = 0; i < 7; i++) {  // a row of round autumn trees along the meadow
        static const uint32_t leaves[] = {0xffe8742a, 0xfff2b632, 0xffd8452f, 0xff6fae3c, 0xfff09a2c, 0xffc9362a, 0xffe5c23a};
        int cx = 30 + i * 96 + (i % 2) * 18, cy = 398 - (i % 3) * 8, r = 32 + (i % 3) * 6;
        fill({cx - 5, cy, 10, 52}, 0xff6b4423);
        for (int y = -r; y <= r; y++)
            for (int x = -r; x <= r; x++)
                if (x * x + y * y <= r * r && cy + y >= 0 && cy + y < H && cx + x >= 0 && cx + x < W)
                    g_px[(size_t)(cy + y) * W + cx + x] = mix(leaves[i], 0xff000000u, std::max(0, (x + y) * 50 / r));
    }
    centered(g_bold, 38, 92, "Reader Rabbit's", RED);
    centered(g_bold, 30, 130, "Kindergarten", INK);
    paragraph(g_reg, 17, 172, "Welcome! This runs your original CD-ROM on today's computers.", INK);
    paragraph(g_reg, 17, 200, "To play, choose the image of your CD: an .iso, or the .cue file of a .cue/.bin pair.", INK);
    if (!busy) {
        fill(button, hover ? 0xffe85050 : RED);
        frame(button, INK);
        centered(g_bold, 19, button.y + button.h / 2 + 7, "Choose CD image\x85", WHITE);
        centered(g_reg, 15, button.y + button.h + 24, "You can also drag the file onto this window.", INK);
    } else {
        Box bar{150, 265, 340, 22};
        fill(bar, CREAM);
        frame(bar, INK);
        fill({bar.x + 3, bar.y + 3, (int)((bar.w - 6) * progress), bar.h - 6}, RED);
    }
    if (!status.empty()) paragraph(g_reg, 16, 318, status, INK);
    centered(g_reg, 13, 468, "Reader Rabbit's Kindergarten \xa9 1998 The Learning Company. Uses the files from your own CD.", DIM);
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
            // the disc is RRK20; other names people give it usually say "reader rabbit" and "kinder"
            bool rrk = l.find("rrk") != std::string::npos ||
                       (l.find("rabbit") != std::string::npos && l.find("kinder") != std::string::npos);
            if (!rrk) continue;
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
                std::string p = host::pickFile("Choose your Reader Rabbit's Kindergarten CD image");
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

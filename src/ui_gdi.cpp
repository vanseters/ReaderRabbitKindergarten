// GDI: device contexts, drawing, bitmaps, palettes, regions, text output (Win32 API).
// Converted from The Yukon Trail port's Windows 3.1 GDI.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>

#include "ui.h"

namespace ui {

Sys g_sys;
Guest g;

std::string Guest::strn(uint32_t a, int n) const {
    if (n < 0) return str(a);
    std::string s;
    for (int i = 0; i < n; i++) s.push_back((char)rb(a + i));
    return s;
}
size_t Guest::wstr(uint32_t a, const std::string& s, size_t bufsize) {
    if (!a || !bufsize) return 0;
    size_t n = std::min(s.size(), bufsize - 1);
    for (size_t i = 0; i < n; i++) wb(a + (uint32_t)i, (uint8_t)s[i]);
    wb(a + (uint32_t)n, 0);
    return n;
}
uint32_t Guest::call(uint32_t fn, std::initializer_list<uint32_t> args) { return emu::cpu->call(fn, args); }
uint32_t Guest::scratchAlloc(uint32_t n) {
    uint32_t a = emu::alloc(n + 16);
    scratch.push_back(a);
    return a;
}
void Guest::scratchRelease(size_t mark) {
    while (scratch.size() > mark) { emu::free(scratch.back()); scratch.pop_back(); }
}

Rect readRect(uint32_t p) { return Rect((int32_t)g.rd(p), (int32_t)g.rd(p + 4), (int32_t)g.rd(p + 8), (int32_t)g.rd(p + 12)); }
void writeRect(uint32_t p, const Rect& r) {
    if (!p) return;
    g.wd(p, (uint32_t)r.l); g.wd(p + 4, (uint32_t)r.t); g.wd(p + 8, (uint32_t)r.r); g.wd(p + 12, (uint32_t)r.b);
}

// ---------------------------------------------------------------------------
// Region
Rect Region::bounds() const {
    Rect b;
    for (auto& r : rects) b = b.unite(r);
    return b;
}
Region Region::intersect(const Rect& r) const {
    Region o;
    for (auto& x : rects) { Rect i = x.inter(r); if (!i.empty()) o.rects.push_back(i); }
    return o;
}
Region Region::intersect(const Region& b) const {
    Region o;
    for (auto& x : rects)
        for (auto& y : b.rects) { Rect i = x.inter(y); if (!i.empty()) o.rects.push_back(i); }
    return o;
}
Region Region::subtract(const Rect& c) const {
    Region o;
    for (auto& x : rects) {
        Rect i = x.inter(c);
        if (i.empty()) { o.rects.push_back(x); continue; }
        if (x.t < i.t) o.rects.push_back(Rect(x.l, x.t, x.r, i.t));
        if (i.b < x.b) o.rects.push_back(Rect(x.l, i.b, x.r, x.b));
        if (x.l < i.l) o.rects.push_back(Rect(x.l, i.t, i.l, i.b));
        if (i.r < x.r) o.rects.push_back(Rect(i.r, i.t, x.r, i.b));
    }
    return o;
}
Region Region::subtract(const Region& b) const {
    Region o = *this;
    for (auto& y : b.rects) o = o.subtract(y);
    return o;
}
Region Region::unite(const Region& b) const {
    Region o = *this;
    Region add = b.subtract(*this);
    o.rects.insert(o.rects.end(), add.rects.begin(), add.rects.end());
    return o;
}
Region Region::offset(int dx, int dy) const {
    Region o;
    for (auto& r : rects) o.rects.push_back(r.offset(dx, dy));
    return o;
}
bool Region::contains(int x, int y) const {
    for (auto& r : rects) if (r.contains(x, y)) return true;
    return false;
}
static void addSpan(Region& o, int y, int x0, int x1) {
    if (x1 <= x0) return;
    // merge with rect above if same span
    for (auto& r : o.rects)
        if (r.b == y && r.l == x0 && r.r == x1) { r.b = y + 1; return; }
    o.rects.push_back(Rect(x0, y, x1, y + 1));
}
Region Region::ellipse(const Rect& rc) {
    Region o;
    double cx = (rc.l + rc.r) / 2.0, cy = (rc.t + rc.b) / 2.0;
    double ax = rc.w() / 2.0, ay = rc.h() / 2.0;
    if (ax <= 0 || ay <= 0) return o;
    for (int y = rc.t; y < rc.b; y++) {
        double dy = (y + 0.5 - cy) / ay;
        if (fabs(dy) > 1) continue;
        double dx = ax * sqrt(1 - dy * dy);
        int x0 = (int)lround(cx - dx), x1 = (int)lround(cx + dx);
        addSpan(o, y, std::max(x0, rc.l), std::min(x1, rc.r));
    }
    return o;
}
Region Region::roundRect(const Rect& rc, int ew, int eh) {
    Region o;
    ew = std::min(ew, rc.w());
    eh = std::min(eh, rc.h());
    double rx = ew / 2.0, ry = eh / 2.0;
    for (int y = rc.t; y < rc.b; y++) {
        double inset = 0;
        double yy = y + 0.5;
        if (ry > 0) {
            double d = 0;
            if (yy < rc.t + ry) d = (rc.t + ry - yy) / ry;
            else if (yy > rc.b - ry) d = (yy - (rc.b - ry)) / ry;
            if (d > 1) continue;
            inset = rx - rx * sqrt(1 - d * d);
        }
        addSpan(o, y, rc.l + (int)lround(inset), rc.r - (int)lround(inset));
    }
    return o;
}
Region Region::polygon(const std::vector<std::pair<int, int>>& pts, bool winding) {
    Region o;
    if (pts.size() < 3) return o;
    int miny = 1 << 30, maxy = -(1 << 30);
    for (auto& p : pts) { miny = std::min(miny, p.second); maxy = std::max(maxy, p.second); }
    size_t n = pts.size();
    for (int y = miny; y < maxy; y++) {
        double sy = y + 0.5;
        std::vector<std::pair<double, int>> xs;
        for (size_t i = 0; i < n; i++) {
            auto a = pts[i], b = pts[(i + 1) % n];
            if (a.second == b.second) continue;
            int dir = a.second < b.second ? 1 : -1;
            double y0 = std::min(a.second, b.second), y1 = std::max(a.second, b.second);
            if (sy < y0 || sy >= y1) continue;
            double x = a.first + (sy - a.second) * (double)(b.first - a.first) / (b.second - a.second);
            xs.push_back({x, dir});
        }
        std::sort(xs.begin(), xs.end());
        if (!winding) {
            for (size_t i = 0; i + 1 < xs.size(); i += 2) addSpan(o, y, (int)lround(xs[i].first), (int)lround(xs[i + 1].first));
        } else {
            int wn = 0;
            for (size_t i = 0; i + 1 < xs.size(); i++) {
                wn += xs[i].second;
                if (wn) addSpan(o, y, (int)lround(xs[i].first), (int)lround(xs[i + 1].first));
            }
        }
    }
    return o;
}

// ---------------------------------------------------------------------------
// objects
uint16_t gdiAdd(std::unique_ptr<GdiObj> o) {
    uint16_t h;
    do { h = g_sys.nextGdi; g_sys.nextGdi += 4; if (g_sys.nextGdi < 0x2000) g_sys.nextGdi = 0x2000; } while (g_sys.objs.count(h) || g_sys.dcs.count(h));
    g_sys.objs[h] = std::move(o);
    return h;
}
GdiObj* gdiGetAny(uint16_t h) {
    auto it = g_sys.objs.find(h);
    return it == g_sys.objs.end() ? nullptr : it->second.get();
}
GdiObj* gdiGet(uint16_t h, GdiType t) {
    GdiObj* o = gdiGetAny(h);
    return o && o->type == t ? o : nullptr;
}
DC* dcGet(uint16_t h) {
    auto it = g_sys.dcs.find(h);
    return it == g_sys.dcs.end() ? nullptr : it->second.get();
}
uint16_t stockObject(int i) { return (i >= 0 && i < 20) ? g_sys.stock[i] : 0; }

static const uint8_t kStatic[20][3] = {
    {0, 0, 0}, {128, 0, 0}, {0, 128, 0}, {128, 128, 0}, {0, 0, 128}, {128, 0, 128}, {0, 128, 128},
    {192, 192, 192}, {192, 220, 192}, {166, 202, 240}, {255, 251, 240}, {160, 160, 164}, {128, 128, 128},
    {255, 0, 0}, {0, 255, 0}, {255, 255, 0}, {0, 0, 255}, {255, 0, 255}, {0, 255, 255}, {255, 255, 255}};

void setStaticColors() {
    for (int i = 0; i < 10; i++) g_sys.syspal[i] = {kStatic[i][0], kStatic[i][1], kStatic[i][2]};
    for (int i = 0; i < 10; i++) g_sys.syspal[246 + i] = {kStatic[10 + i][0], kStatic[10 + i][1], kStatic[10 + i][2]};
    g_sys.palChanged = true;
}

static std::unique_ptr<GdiObj> makeFont(int height, int weight, const char* face, int pitch) {
    auto o = std::make_unique<GdiObj>();
    o->type = GdiType::Font;
    o->logfont.assign(50, 0);
    o->logfont[0] = (uint8_t)height; o->logfont[1] = (uint8_t)((unsigned)height >> 8);
    o->logfont[8] = (uint8_t)weight; o->logfont[9] = (uint8_t)(weight >> 8);
    o->logfont[17] = (uint8_t)pitch;
    strncpy((char*)&o->logfont[18], face, 31);
    o->font = fontCreate(o->logfont.data());
    return o;
}

void gdiInitStock() {
    setStaticColors();
    for (int i = 10; i < 246; i++) g_sys.syspal[i] = {0, 0, 0};
    auto brush = [](uint32_t c, int style) {
        auto o = std::make_unique<GdiObj>();
        o->type = GdiType::Brush; o->stock = true; o->color = c; o->brushStyle = style;
        return gdiAdd(std::move(o));
    };
    auto pen = [](uint32_t c, int style) {
        auto o = std::make_unique<GdiObj>();
        o->type = GdiType::Pen; o->stock = true; o->color = c; o->penStyle = style;
        return gdiAdd(std::move(o));
    };
    auto font = [](int height, int weight, const char* face, int pitch) {
        auto o = makeFont(height, weight, face, pitch);
        o->stock = true;
        return gdiAdd(std::move(o));
    };
    g_sys.stock[0] = brush(0xffffff, 0);
    g_sys.stock[1] = brush(0xc0c0c0, 0);
    g_sys.stock[2] = brush(0x808080, 0);
    g_sys.stock[3] = brush(0x404040, 0);
    g_sys.stock[4] = brush(0x000000, 0);
    g_sys.stock[5] = brush(0, 1);
    g_sys.stock[6] = pen(0xffffff, 0);
    g_sys.stock[7] = pen(0x000000, 0);
    g_sys.stock[8] = pen(0, 5);
    g_sys.stock[10] = font(12, 400, "Courier New", 0x31);
    g_sys.stock[11] = font(12, 400, "Courier New", 0x31);
    g_sys.stock[12] = font(-11, 400, "MS Sans Serif", 0x22);
    g_sys.stock[13] = font(-12, 700, "System", 0x22);
    g_sys.stock[14] = g_sys.stock[13];
    g_sys.stock[16] = font(16, 400, "Courier New", 0x31);
    g_sys.stock[17] = g_sys.stock[12];  // DEFAULT_GUI_FONT
    {
        auto o = std::make_unique<GdiObj>();
        o->type = GdiType::Palette; o->stock = true;
        for (int i = 0; i < 20; i++) o->pal.push_back({kStatic[i][0], kStatic[i][1], kStatic[i][2], 0});
        o->palMap.resize(20);
        for (int i = 0; i < 20; i++) o->palMap[i] = (uint8_t)(i < 10 ? i : 236 + i);
        g_sys.stock[15] = gdiAdd(std::move(o));
    }
}

// Menus, captions and dialogs use MS Sans Serif 8 (Windows 95 look).
FontInst* sysFont() { return gdiGet(g_sys.stock[12], GdiType::Font)->font.get(); }
FontInst* dlgFont() { return gdiGet(g_sys.stock[12], GdiType::Font)->font.get(); }

// ---------------------------------------------------------------------------
// colours
uint8_t nearestSysColor(int r, int g_, int b) {
    int best = 0, bd = 1 << 30;
    for (int i = 0; i < 256; i++) {
        auto& c = g_sys.syspal[i];
        int dr = c[0] - r, dg = c[1] - g_, db = c[2] - b;
        int d = dr * dr * 3 + dg * dg * 4 + db * db * 2;
        if (d < bd) { bd = d; best = i; if (!d) break; }
    }
    return (uint8_t)best;
}

static uint8_t nearestInTable(const std::vector<std::array<uint8_t, 3>>& t, int r, int g_, int b) {
    int best = 0, bd = 1 << 30;
    for (size_t i = 0; i < t.size(); i++) {
        int dr = t[i][0] - r, dg = t[i][1] - g_, db = t[i][2] - b;
        int d = dr * dr * 3 + dg * dg * 4 + db * db * 2;
        if (d < bd) { bd = d; best = (int)i; if (!d) break; }
    }
    return (uint8_t)best;
}

static GdiObj* dcPalette(DC* dc) {
    GdiObj* p = dc ? gdiGet(dc->palette, GdiType::Palette) : nullptr;
    return p ? p : gdiGet(g_sys.stock[15], GdiType::Palette);
}

static GdiObj* dcBitmap(DC* dc) { return (dc && dc->memory) ? gdiGet(dc->bitmap, GdiType::Bitmap) : nullptr; }

uint8_t colorToIndex(DC* dc, uint32_t c) {
    uint8_t type = (uint8_t)(c >> 24);
    GdiObj* bm = dcBitmap(dc);
    if (type == 1) {  // PALETTEINDEX
        GdiObj* p = dcPalette(dc);
        uint16_t i = (uint16_t)c;
        if (bm && !bm->colorTable.empty()) return (uint8_t)i;
        if (i < p->palMap.size()) return p->palMap[i];
        return 0;
    }
    int r = c & 0xff, g_ = (c >> 8) & 0xff, b = (c >> 16) & 0xff;
    if (bm && bm->bpp == 1) return (r + g_ + b) >= 384 ? 1 : 0;
    if (bm && !bm->colorTable.empty()) return nearestInTable(bm->colorTable, r, g_, b);
    if (type == 2) {  // PALETTERGB
        GdiObj* p = dcPalette(dc);
        int best = 0, bd = 1 << 30;
        for (size_t i = 0; i < p->pal.size(); i++) {
            int dr = p->pal[i][0] - r, dg = p->pal[i][1] - g_, db = p->pal[i][2] - b;
            int d = dr * dr + dg * dg + db * db;
            if (d < bd) { bd = d; best = (int)i; }
        }
        return best < (int)p->palMap.size() ? p->palMap[best] : 0;
    }
    return nearestSysColor(r, g_, b);
}

// ---------------------------------------------------------------------------
// drawing surfaces: 8-bit indexed (system palette or a DIB colour table), 1 bpp (one byte per pixel,
// 0/1), 16-bit 555/565 and 24/32-bit true colour. Pixel values are in the surface's own format.
enum class PxFmt { Mono, Idx8, Rgb555, Rgb565, Rgb24, Xrgb32 };

struct Surf {
    uint8_t* px = nullptr;  // row 0 (top)
    int w = 0, h = 0, pitch = 0;
    PxFmt fmt = PxFmt::Idx8;
    bool mono = false;
    const std::vector<std::array<uint8_t, 3>>* ctab = nullptr;  // Idx8 colour table (nullptr: system palette)
    int ox = 0, oy = 0;  // DC origin in surface coords
    Region clip;         // surface coords
    bool ok() const { return px != nullptr; }
    uint8_t* row(int y) const { return px + (ptrdiff_t)y * pitch; }
    bool trueColor() const { return fmt >= PxFmt::Rgb555; }
    int bypp() const { return fmt == PxFmt::Xrgb32 ? 4 : fmt == PxFmt::Rgb24 ? 3 : trueColor() ? 2 : 1; }
    uint32_t mask() const {
        switch (fmt) {
            case PxFmt::Mono: return 1;
            case PxFmt::Idx8: return 0xff;
            case PxFmt::Rgb555: return 0x7fff;
            case PxFmt::Rgb565: return 0xffff;
            default: return 0xffffff;
        }
    }
    uint32_t get(int x, int y) const {
        const uint8_t* p = row(y) + (ptrdiff_t)x * bypp();
        switch (bypp()) {
            case 1: return *p;
            case 2: { uint16_t v; memcpy(&v, p, 2); return v; }
            case 3: return p[0] | (p[1] << 8) | (p[2] << 16);
            default: { uint32_t v; memcpy(&v, p, 4); return v & 0xffffff; }
        }
    }
    void put(int x, int y, uint32_t v) {
        uint8_t* p = row(y) + (ptrdiff_t)x * bypp();
        switch (bypp()) {
            case 1: *p = (uint8_t)v; break;
            case 2: { uint16_t s = (uint16_t)v; memcpy(p, &s, 2); break; }
            case 3: p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); break;
            default: memcpy(p, &v, 4); break;
        }
    }
};

static inline uint32_t packRGB(PxFmt f, int r, int g_, int b) {
    switch (f) {
        case PxFmt::Mono: return (r + g_ + b) >= 384 ? 1 : 0;
        case PxFmt::Rgb555: return (uint32_t)(((r >> 3) << 10) | ((g_ >> 3) << 5) | (b >> 3));
        case PxFmt::Rgb565: return (uint32_t)(((r >> 3) << 11) | ((g_ >> 2) << 5) | (b >> 3));
        case PxFmt::Rgb24: case PxFmt::Xrgb32: return (uint32_t)((r << 16) | (g_ << 8) | b);
        default: return nearestSysColor(r, g_, b);
    }
}

// pixel value -> r, g, b
static inline void unpackRGB(const Surf& s, uint32_t v, int& r, int& g_, int& b) {
    switch (s.fmt) {
        case PxFmt::Mono: r = g_ = b = v ? 255 : 0; return;
        case PxFmt::Idx8: {
            const auto& c = (s.ctab && !s.ctab->empty()) ? (*s.ctab)[std::min<size_t>(v & 0xff, s.ctab->size() - 1)] : g_sys.syspal[v & 0xff];
            r = c[0]; g_ = c[1]; b = c[2];
            return;
        }
        case PxFmt::Rgb555: r = ((v >> 10) & 31) * 255 / 31; g_ = ((v >> 5) & 31) * 255 / 31; b = (v & 31) * 255 / 31; return;
        case PxFmt::Rgb565: r = ((v >> 11) & 31) * 255 / 31; g_ = ((v >> 5) & 63) * 255 / 63; b = (v & 31) * 255 / 31; return;
        default: r = (v >> 16) & 0xff; g_ = (v >> 8) & 0xff; b = v & 0xff; return;
    }
}

// COLORREF -> r, g, b (PALETTEINDEX resolved through the DC's palette)
static void colorRGB(DC* dc, uint32_t c, int& r, int& g_, int& b) {
    if ((c >> 24) == 1) {
        GdiObj* p = dcPalette(dc);
        uint16_t i = (uint16_t)c;
        if (i < p->pal.size()) { r = p->pal[i][0]; g_ = p->pal[i][1]; b = p->pal[i][2]; return; }
        r = g_ = b = 0;
        return;
    }
    r = c & 0xff; g_ = (c >> 8) & 0xff; b = (c >> 16) & 0xff;
}

// COLORREF -> pixel value on the DC's surface
static uint32_t colorToPixel(DC* dc, const Surf& s, uint32_t c) {
    if (s.fmt == PxFmt::Idx8 || s.fmt == PxFmt::Mono) return colorToIndex(dc, c);
    int r, g_, b;
    colorRGB(dc, c, r, g_, b);
    return packRGB(s.fmt, r, g_, b);
}

uint32_t indexToScreenPixel(uint8_t i) {
    auto& c = g_sys.syspal[i];
    return (uint32_t)((c[0] << 16) | (c[1] << 8) | c[2]);
}

static PxFmt bitmapFmt(const GdiObj* bm) {
    switch (bm->bpp) {
        case 1: return PxFmt::Mono;
        case 16: return bm->rgb565 ? PxFmt::Rgb565 : PxFmt::Rgb555;
        case 24: return PxFmt::Rgb24;
        case 32: return PxFmt::Xrgb32;
        default: return PxFmt::Idx8;
    }
}

static bool bitmapSurf(GdiObj* bm, Surf& s) {
    if (!bm) return false;
    s.fmt = bitmapFmt(bm);
    if (bm->guestBits) {
        // guestBits is row 0 (the top row); bottom-up DIBs have a negative pitch
        uint32_t span = (uint32_t)std::abs(bm->guestPitch) * (uint32_t)bm->bh;
        uint32_t lowest = bm->guestPitch >= 0 ? bm->guestBits : bm->guestBits - (uint32_t)(-bm->guestPitch) * (bm->bh - 1);
        if (!emu::mem->valid(lowest, span)) return false;
        s.px = emu::mem->ptr(bm->guestBits);
        s.pitch = bm->guestPitch;
    } else {
        if (bm->bits.empty()) return false;
        s.px = bm->bits.data();
        s.pitch = bm->bw * s.bypp();
    }
    s.w = bm->bw;
    s.h = bm->bh;
    s.mono = bm->bpp == 1;
    if (s.fmt == PxFmt::Idx8 && !bm->colorTable.empty()) s.ctab = &bm->colorTable;
    return true;
}

static Surf screenSurf() {
    Surf s;
    s.px = (uint8_t*)g_sys.screen.data();
    s.w = Sys::W;
    s.h = Sys::H;
    s.pitch = Sys::W * 4;
    s.fmt = PxFmt::Xrgb32;
    s.clip = Region(Rect(0, 0, s.w, s.h));
    return s;
}

static Surf surfOf(DC* dc) {
    Surf s;
    if (!dc) return s;
    if (dc->memory) {
        GdiObj* bm = gdiGet(dc->bitmap, GdiType::Bitmap);
        if (!bitmapSurf(bm, s)) return Surf();
        s.clip = Region(Rect(0, 0, s.w, s.h));
        if (dc->hasClip) s.clip = s.clip.intersect(dc->clip);
        return s;
    }
    Wnd* w = wndGet(dc->hwnd);
    s = screenSurf();
    if (!w) {  // screen DC
        if (dc->hasClip) s.clip = s.clip.intersect(dc->clip);
        return s;
    }
    Rect base = dc->clientArea ? w->cr : w->wr;
    s.ox = base.l;
    s.oy = base.t;
    s.clip = visibleRegion(w, dc->clientArea);
    if (dc->hasPaintRgn) s.clip = s.clip.intersect(dc->paintRgn);
    if (dc->hasClip) s.clip = s.clip.intersect(dc->clip.offset(s.ox, s.oy));
    return s;
}

static inline uint32_t rop2(int rop, uint32_t p, uint32_t d, uint32_t m) {
    switch (rop) {
        case 1: return 0;
        case 2: return ~(p | d) & m;
        case 3: return d & ~p & m;
        case 4: return ~p & m;
        case 5: return p & ~d & m;
        case 6: return ~d & m;
        case 7: return (p ^ d) & m;
        case 8: return ~(p & d) & m;
        case 9: return p & d;
        case 10: return ~(p ^ d) & m;
        case 11: return d;
        case 12: return (d | ~p) & m;
        case 14: return (p | ~d) & m;
        case 15: return p | d;
        case 16: return m;
        default: return p;
    }
}

static void fillSurf(Surf& s, const Rect& r0, uint32_t color, int rop = 13) {
    uint32_t m = s.mask();
    for (auto& cr : s.clip.rects) {
        Rect r = r0.inter(cr).inter(Rect(0, 0, s.w, s.h));
        if (r.empty()) continue;
        for (int y = r.t; y < r.b; y++) {
            if (rop == 13 && s.bypp() == 1) { memset(s.row(y) + r.l, (int)color, (size_t)r.w()); continue; }
            for (int x = r.l; x < r.r; x++) s.put(x, y, rop == 13 ? color : rop2(rop, color, s.get(x, y), m));
        }
    }
}

static inline void plot(Surf& s, int x, int y, uint32_t c, int rop) {
    if (x < 0 || y < 0 || x >= s.w || y >= s.h) return;
    if (!s.clip.contains(x, y)) return;
    s.put(x, y, rop == 13 ? c : rop2(rop, c, s.get(x, y), s.mask()));
}

void fillRectScreen(const Rect& r, uint8_t color) {
    Surf s = screenSurf();
    fillSurf(s, r, indexToScreenPixel(color));
}

void frameRectScreen(const Rect& r, uint8_t c) {
    fillRectScreen(Rect(r.l, r.t, r.r, r.t + 1), c);
    fillRectScreen(Rect(r.l, r.b - 1, r.r, r.b), c);
    fillRectScreen(Rect(r.l, r.t, r.l + 1, r.b), c);
    fillRectScreen(Rect(r.r - 1, r.t, r.r, r.b), c);
}

static uint32_t brushPixel(DC* dc, const Surf& s, GdiObj* br) { return colorToPixel(dc, s, br->color); }

// system colours (COLOR_xxx), Windows 95 defaults
uint32_t sysColor(int i) {
    static const uint32_t c[25] = {0xc0c0c0, 0x000000, 0x800000, 0x808080, 0xc0c0c0, 0xffffff, 0x000000, 0x000000,
                                   0x000000, 0xffffff, 0xc0c0c0, 0xc0c0c0, 0x808080, 0x800000, 0xffffff, 0xc0c0c0,
                                   0x808080, 0x808080, 0x000000, 0xc0c0c0, 0xffffff, 0x000000, 0xdfdfdf, 0x000000,
                                   0xe1ffff};
    return (i >= 0 && i < 25) ? c[i] : 0;
}

void fillRectDC(DC* dc, const Rect& r, uint32_t hbr) {
    GdiObj* br = gdiGet((uint16_t)hbr, GdiType::Brush);
    if (!br && hbr > 0 && hbr <= 25) {  // COLOR_xxx + 1
        Surf s = surfOf(dc);
        if (!s.ok()) return;
        fillSurf(s, r.offset(s.ox, s.oy), colorToPixel(dc, s, sysColor((int)hbr - 1)));
        return;
    }
    if (!br || br->brushStyle == 1) return;
    Surf s = surfOf(dc);
    if (!s.ok()) return;
    fillSurf(s, r.offset(s.ox, s.oy), brushPixel(dc, s, br));
}

// ---------------------------------------------------------------------------
// lines and shapes
static void lineSurf(Surf& s, int x0, int y0, int x1, int y1, uint32_t c, int rop, int width, int style) {
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    int step = 0;
    for (;;) {
        if (x0 == x1 && y0 == y1) break;  // last point excluded (Windows semantics)
        bool on = true;
        if (style == 1) on = (step % 24) < 18;
        else if (style == 2) on = (step % 6) < 3;
        else if (style == 3) on = (step % 30) < 18 || ((step % 30) >= 24 && (step % 30) < 27);
        if (on) {
            if (width <= 1) plot(s, x0, y0, c, rop);
            else {
                int h = width / 2;
                for (int yy = -h; yy < width - h; yy++)
                    for (int xx = -h; xx < width - h; xx++) plot(s, x0 + xx, y0 + yy, c, rop);
            }
        }
        step++;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

static void penLine(DC* dc, Surf& s, int x0, int y0, int x1, int y1) {
    GdiObj* pen = gdiGet(dc->pen, GdiType::Pen);
    if (!pen || pen->penStyle == 5) return;
    lineSurf(s, x0 + s.ox, y0 + s.oy, x1 + s.ox, y1 + s.oy, colorToPixel(dc, s, pen->color), dc->rop2, pen->penWidth,
             pen->penStyle);
}

static void fillRegionSurf(DC* dc, Surf& s, const Region& rgn, uint32_t hbr) {
    GdiObj* br = gdiGet((uint16_t)hbr, GdiType::Brush);
    if (!br || br->brushStyle == 1) return;
    uint32_t c = brushPixel(dc, s, br);
    for (auto& r : rgn.rects) fillSurf(s, r.offset(s.ox, s.oy), c, dc->rop2);
}

static void outlineRegion(DC* dc, Surf& s, const Region& rgn) {
    GdiObj* pen = gdiGet(dc->pen, GdiType::Pen);
    if (!pen || pen->penStyle == 5) return;
    uint32_t c = colorToPixel(dc, s, pen->color);
    Rect b = rgn.bounds();
    for (int y = b.t; y < b.b; y++)
        for (int x = b.l; x < b.r; x++) {
            if (!rgn.contains(x, y)) continue;
            bool edge = !rgn.contains(x - 1, y) || !rgn.contains(x + 1, y) || !rgn.contains(x, y - 1) || !rgn.contains(x, y + 1);
            if (edge) plot(s, x + s.ox, y + s.oy, c, dc->rop2);
        }
}

// ---------------------------------------------------------------------------
// text
FontInst* dcFont(DC* dc) {
    GdiObj* f = dc ? gdiGet(dc->font, GdiType::Font) : nullptr;
    if (!f) f = gdiGet(g_sys.stock[13], GdiType::Font);
    if (!f->font) f->font = fontCreate(f->logfont.data());
    return f->font.get();
}

static void drawGlyphs(Surf& s, int x, int y, const std::string& str, FontInst* f, uint32_t color, bool mono) {
    int pen = x;
    for (unsigned char ch : str) {
        const Glyph& gl = f->glyph(ch);
        int gx = pen + gl.left, gy = y + f->ascent - gl.top;
        for (int j = 0; j < gl.h; j++)
            for (int i = 0; i < gl.w; i++)
                if (gl.px[j * gl.w + i]) plot(s, gx + i, gy + j, mono ? (color ? 1 : 0) : color, 13);
        pen += gl.adv;
    }
    if (f->underline || f->strike) {
        int w = pen - x;
        int uy = f->underline ? y + f->ascent + 1 : y + f->ascent - f->ascent / 3;
        for (int i = 0; i < w; i++) plot(s, x + i, uy, color, 13);
    }
}

void drawTextScreen(int x, int y, const std::string& str, uint8_t color, FontInst* f, const Rect& clip) {
    Surf s = screenSurf();
    s.clip = Region(clip);
    drawGlyphs(s, x, y, str, f, indexToScreenPixel(color), false);
}

void textOutDC(DC* dc, int x, int y, const std::string& str, const Rect* opaque) {
    Surf s = surfOf(dc);
    if (!s.ok()) return;
    FontInst* f = dcFont(dc);
    int w = f->textWidth(str);
    if (dc->textAlign & 1) { x = dc->curX; y = dc->curY; }
    int ha = dc->textAlign & 6, va = dc->textAlign & 24;
    if (ha == 2) x -= w;
    else if (ha == 6) x -= w / 2;
    if (va == 8) y -= f->height;
    else if (va == 24) y -= f->ascent;
    if (dc->textAlign & 1) dc->curX = (ha == 2) ? x : x + w;
    uint32_t bk = colorToPixel(dc, s, dc->bkColor);
    if (opaque) fillSurf(s, opaque->offset(s.ox, s.oy), bk);
    else if (dc->bkMode == 2) fillSurf(s, Rect(x, y, x + w, y + f->height).offset(s.ox, s.oy), bk);
    drawGlyphs(s, x + s.ox, y + s.oy, str, f, colorToPixel(dc, s, dc->textColor), s.mono);
}

// Draws text with DrawText semantics. Returns height.
int drawTextDC(DC* dc, const std::string& text, Rect rc, uint32_t fmt) {
    FontInst* f = dcFont(dc);
    bool prefix = !(fmt & 0x800);
    int lh = f->height + ((fmt & 0x200) ? f->extLeading : 0);
    struct Line { std::string s; int underlineIdx = -1; };
    std::vector<Line> lines;
    auto stripPrefix = [&](const std::string& in, int& ul) {
        std::string o;
        ul = -1;
        for (size_t i = 0; i < in.size(); i++) {
            if (prefix && in[i] == '&') {
                if (i + 1 < in.size() && in[i + 1] == '&') { o.push_back('&'); i++; continue; }
                ul = (int)o.size();
                continue;
            }
            o.push_back(in[i] == '\t' ? ' ' : in[i]);
        }
        return o;
    };
    std::vector<std::string> paras;
    if (fmt & 0x20) paras.push_back(text);
    else {
        std::string cur;
        for (size_t i = 0; i < text.size(); i++) {
            if (text[i] == '\r') { if (i + 1 < text.size() && text[i + 1] == '\n') i++; paras.push_back(cur); cur.clear(); }
            else if (text[i] == '\n') { paras.push_back(cur); cur.clear(); }
            else cur.push_back(text[i]);
        }
        paras.push_back(cur);
    }
    for (auto& p : paras) {
        int ul;
        std::string s = stripPrefix(p, ul);
        if ((fmt & 0x10) && !(fmt & 0x20)) {
            size_t start = 0;
            while (start <= s.size()) {
                size_t end = s.size();
                if (f->textWidth(s.substr(start)) > rc.w()) {
                    size_t lastBreak = std::string::npos;
                    for (size_t i = start; i < s.size(); i++) {
                        if (s[i] == ' ') {
                            if (f->textWidth(s.substr(start, i - start)) > rc.w()) break;
                            lastBreak = i;
                        }
                    }
                    if (lastBreak == std::string::npos) {
                        size_t sp = s.find(' ', start);
                        end = sp == std::string::npos ? s.size() : sp;
                    } else end = lastBreak;
                }
                Line l;
                l.s = s.substr(start, end - start);
                if (ul >= (int)start && ul < (int)end) l.underlineIdx = ul - (int)start;
                lines.push_back(l);
                if (end >= s.size()) break;
                start = end + 1;
                while (start < s.size() && s[start] == ' ') start++;
            }
        } else {
            Line l;
            l.s = s;
            l.underlineIdx = ul;
            lines.push_back(l);
        }
    }
    int total = (int)lines.size() * lh;
    if (fmt & 0x400) return total;  // DT_CALCRECT handled by caller
    Surf s = surfOf(dc);
    if (!s.ok()) return total;
    int y = rc.t;
    if (fmt & 0x20) {
        if (fmt & 4) y = rc.t + (rc.h() - f->height) / 2;
        else if (fmt & 8) y = rc.b - f->height;
    }
    Region saveClip = s.clip;
    if (!(fmt & 0x100)) s.clip = s.clip.intersect(rc.offset(s.ox, s.oy));
    uint32_t tc = colorToPixel(dc, s, dc->textColor);
    for (auto& l : lines) {
        int w = f->textWidth(l.s);
        int x = rc.l;
        if (fmt & 1) x = rc.l + (rc.w() - w) / 2;
        else if (fmt & 2) x = rc.r - w;
        if (dc->bkMode == 2) fillSurf(s, Rect(x, y, x + w, y + f->height).offset(s.ox, s.oy), colorToPixel(dc, s, dc->bkColor));
        drawGlyphs(s, x + s.ox, y + s.oy, l.s, f, tc, s.mono);
        if (l.underlineIdx >= 0 && l.underlineIdx < (int)l.s.size()) {
            int ux = x + f->textWidth(l.s.substr(0, l.underlineIdx));
            int uw = f->textWidth(l.s.substr(l.underlineIdx, 1));
            for (int i = 0; i < uw; i++) plot(s, ux + i + s.ox, y + f->ascent + 1 + s.oy, tc, 13);
        }
        y += lh;
    }
    s.clip = saveClip;
    return total;
}

// ---------------------------------------------------------------------------
// DC management
uint16_t dcCreateForWindow(uint16_t hwnd, bool client, bool paint) {
    auto dc = std::make_unique<DC>();
    dc->hwnd = hwnd;
    dc->clientArea = client;
    dc->paint = paint;
    dc->pen = g_sys.stock[7];
    dc->brush = g_sys.stock[0];
    dc->font = g_sys.stock[13];
    dc->palette = g_sys.stock[15];
    uint16_t h;
    do { h = g_sys.nextGdi; g_sys.nextGdi += 4; if (g_sys.nextGdi < 0x2000) g_sys.nextGdi = 0x2000; } while (g_sys.objs.count(h) || g_sys.dcs.count(h));
    dc->h = h;
    g_sys.dcs[h] = std::move(dc);
    return h;
}

uint16_t dcCreateMemory() {
    uint16_t h = dcCreateForWindow(0, true, false);
    DC* dc = dcGet(h);
    dc->memory = true;
    auto o = std::make_unique<GdiObj>();
    o->type = GdiType::Bitmap;
    o->bw = o->bh = 1;
    o->bpp = 1;
    o->bits.assign(1, 0);
    o->stock = true;
    dc->bitmap = gdiAdd(std::move(o));
    return h;
}

void dcRelease(uint16_t hdc) {
    DC* dc = dcGet(hdc);
    if (!dc) return;
    if (dc->memory) {
        GdiObj* bm = gdiGet(dc->bitmap, GdiType::Bitmap);
        if (bm) bm->selectedIn = 0;
    }
    g_sys.dcs.erase(hdc);
}

// ---------------------------------------------------------------------------
// palettes
static void realize(DC* dc, GdiObj* pal) {
    if (!pal || pal->stock) return;
    pal->palMap.assign(pal->pal.size(), 0);
    bool changed = false;
    if (g_sys.noStatic) {
        // SYSPAL_NOSTATIC: the palette owns entries 1..254 one to one (an identity palette); 0 and 255
        // stay black and white.
        for (size_t i = 0; i < pal->pal.size() && i < 256; i++) {
            auto& e = pal->pal[i];
            if (i == 0 || i == 255) { pal->palMap[i] = (uint8_t)i; continue; }
            auto& c = g_sys.syspal[i];
            if (c[0] != e[0] || c[1] != e[1] || c[2] != e[2]) changed = true;
            c = {e[0], e[1], e[2]};
            pal->palMap[i] = (uint8_t)i;
        }
        if (changed) g_sys.palChanged = true;
        (void)dc;
        return;
    }
    int next = 10;
    for (size_t i = 0; i < pal->pal.size(); i++) {
        auto& e = pal->pal[i];
        uint8_t flags = e[3];
        if (flags & 0x02) {  // PC_EXPLICIT
            pal->palMap[i] = (uint8_t)(e[0] | (e[1] << 8));
            continue;
        }
        if (!(flags & 0x05)) {
            int found = -1;
            for (int k : {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 246, 247, 248, 249, 250, 251, 252, 253, 254, 255}) {
                auto& c = g_sys.syspal[k];
                if (c[0] == e[0] && c[1] == e[1] && c[2] == e[2]) { found = k; break; }
            }
            if (found >= 0) { pal->palMap[i] = (uint8_t)found; continue; }
            bool reused = false;
            for (size_t j = 0; j < i; j++) {
                auto& o = pal->pal[j];
                if (!(o[3] & 0x07) && o[0] == e[0] && o[1] == e[1] && o[2] == e[2] && pal->palMap[j] >= 10 && pal->palMap[j] < 246) {
                    pal->palMap[i] = pal->palMap[j];
                    reused = true;
                    break;
                }
            }
            if (reused) continue;
        }
        if (next < 246) {
            auto& c = g_sys.syspal[next];
            if (c[0] != e[0] || c[1] != e[1] || c[2] != e[2]) changed = true;
            c = {e[0], e[1], e[2]};
            pal->palMap[i] = (uint8_t)next++;
        } else {
            pal->palMap[i] = nearestSysColor(e[0], e[1], e[2]);
        }
    }
    if (changed) g_sys.palChanged = true;
    (void)dc;
}

// ---------------------------------------------------------------------------
// raster ops
static inline uint32_t rop3(uint8_t code, uint32_t p, uint32_t s, uint32_t d) {
    uint32_t r = 0;
    for (int idx = 0; idx < 8; idx++) {
        if (!((code >> idx) & 1)) continue;
        r |= ((idx & 4) ? p : ~p) & ((idx & 2) ? s : ~s) & ((idx & 1) ? d : ~d);
    }
    return r;
}

static bool usesSource(uint8_t code) { return ((code >> 2) & 0x33) != (code & 0x33); }
static bool usesPattern(uint8_t code) { return ((code >> 4) & 0x0f) != (code & 0x0f); }

// Generic blit of a source pixel fetcher into a DC. The fetcher returns pixels already in the destination
// surface's format.
template <typename Fetch>
static void blitInto(DC* dst, int dx, int dy, int dw, int dh, uint32_t rop, Fetch fetch, int sw, int sh, int sx0, int sy0,
                     bool hasSrc) {
    Surf s = surfOf(dst);
    if (!s.ok()) return;
    uint8_t code = (uint8_t)(rop >> 16);
    uint32_t pat = 0, m = s.mask();
    if (usesPattern(code)) {
        GdiObj* br = gdiGet(dst->brush, GdiType::Brush);
        pat = br && br->brushStyle != 1 ? colorToPixel(dst, s, br->color) : 0;
    }
    if (dw == 0 || dh == 0) return;
    int adw = abs(dw), adh = abs(dh);
    int ox = dw < 0 ? dx + dw : dx, oy = dh < 0 ? dy + dh : dy;
    Rect dr = Rect(ox, oy, ox + adw, oy + adh).offset(s.ox, s.oy);
    bool scale = hasSrc && (sw != adw || sh != adh);
    for (auto& cr : s.clip.rects) {
        Rect r = dr.inter(cr).inter(Rect(0, 0, s.w, s.h));
        if (r.empty()) continue;
        for (int y = r.t; y < r.b; y++) {
            int ry = y - dr.t;
            if (dh < 0) ry = adh - 1 - ry;
            int syy = hasSrc ? sy0 + (scale ? (int)((int64_t)ry * sh / adh) : ry) : 0;
            for (int x = r.l; x < r.r; x++) {
                int rx = x - dr.l;
                if (dw < 0) rx = adw - 1 - rx;
                uint32_t sv = 0;
                bool valid = true;
                if (hasSrc) sv = fetch(sx0 + (scale ? (int)((int64_t)rx * sw / adw) : rx), syy, valid);
                if (!valid) continue;
                uint32_t d;
                switch (code) {
                    case 0xcc: d = sv; break;
                    case 0xf0: d = pat; break;
                    case 0x00: d = 0; break;
                    case 0xff: d = m; break;
                    case 0x55: d = ~s.get(x, y) & m; break;
                    case 0x88: d = sv & s.get(x, y); break;
                    case 0xee: d = sv | s.get(x, y); break;
                    case 0x66: d = sv ^ s.get(x, y); break;
                    case 0x5a: d = pat ^ s.get(x, y); break;
                    default: d = rop3(code, pat, sv, s.get(x, y)) & m; break;
                }
                s.put(x, y, d);
            }
        }
    }
}

// Converts pixels of one surface format to another (colour tables, mono expansion with the DC colours).
struct PixelConv {
    const Surf* src = nullptr;
    const Surf* dst = nullptr;
    DC* dstDC = nullptr;
    bool identity = false;
    uint32_t fg = 0, bg = 0;  // mono source: 0 -> text colour, 1 -> background colour
    uint32_t srcBk = 0;       // colour source -> mono destination: the source DC's background colour is white
    std::vector<uint32_t> map;  // Idx8 source -> destination pixel
    std::unordered_map<uint32_t, uint32_t> cache;
    uint32_t operator()(uint32_t v) {
        if (identity) return v;
        if (src->mono) return v ? bg : fg;
        if (!map.empty()) return map[v & 0xff];
        if (dst->mono) return v == srcBk ? 1 : 0;
        int r, g_, b;
        unpackRGB(*src, v, r, g_, b);
        if (dst->trueColor()) return packRGB(dst->fmt, r, g_, b);
        auto it = cache.find(v);
        if (it != cache.end()) return it->second;
        uint32_t o = colorToPixel(dstDC, *dst, (uint32_t)(r | (g_ << 8) | (b << 16)));
        cache[v] = o;
        return o;
    }
};

static void setupConv(PixelConv& cv, const Surf& src, DC* srcDC, const Surf& dst, DC* dstDC) {
    cv.src = &src;
    cv.dst = &dst;
    cv.dstDC = dstDC;
    if (src.fmt == dst.fmt && (src.fmt != PxFmt::Idx8 || src.ctab == dst.ctab || (src.ctab && dst.ctab && *src.ctab == *dst.ctab))) {
        cv.identity = true;
        return;
    }
    if (src.mono) {
        cv.fg = colorToPixel(dstDC, dst, dstDC->textColor);
        cv.bg = colorToPixel(dstDC, dst, dstDC->bkColor);
        return;
    }
    if (dst.mono) {
        cv.srcBk = srcDC ? colorToPixel(srcDC, src, srcDC->bkColor) : 0xffffffu;
        return;
    }
    if (src.fmt == PxFmt::Idx8) {
        cv.map.resize(256);
        for (int i = 0; i < 256; i++) {
            int r, g_, b;
            unpackRGB(src, (uint32_t)i, r, g_, b);
            if (dst.trueColor()) cv.map[i] = packRGB(dst.fmt, r, g_, b);
            else if (dst.ctab && !dst.ctab->empty()) cv.map[i] = nearestInTable(*dst.ctab, r, g_, b);
            else {
                auto& sp = g_sys.syspal[i];
                cv.map[i] = (!src.ctab && true) ? (uint32_t)i : (sp[0] == r && sp[1] == g_ && sp[2] == b) ? (uint32_t)i : nearestSysColor(r, g_, b);
            }
        }
    }
}

// Fast path for WinG-style blits: a bitmap (possibly in guest memory) copied or stretched into a DC.
void blitBitmapToDC(DC* dst, int dx, int dy, int w, int h, GdiObj* bm, int sx, int sy, int sw, int sh) {
    Surf ss;
    if (!dst || !bitmapSurf(bm, ss)) return;
    Surf ds = surfOf(dst);
    if (!ds.ok()) return;
    PixelConv cv;
    setupConv(cv, ss, nullptr, ds, dst);
    blitInto(dst, dx, dy, w, h, 0xcc0020, [&](int x, int y, bool& valid) -> uint32_t {
        if (x < 0 || y < 0 || x >= ss.w || y >= ss.h) { valid = false; return 0; }
        return cv(ss.get(x, y));
    }, sw, sh, sx, sy, true);
}

// ---------------------------------------------------------------------------
// DIBs
struct DibInfo {
    int w = 0, h = 0, bpp = 0;
    bool topDown = false;
    uint32_t compression = 0;
    int stride = 0;
    std::vector<uint32_t> colorMap;  // per colour-table entry -> destination pixel
    PxFmt fmt16 = PxFmt::Rgb555;
    uint32_t bits = 0;
    Surf dst;
    DC* dc = nullptr;
};

static bool parseDib(DC* dc, uint32_t bmi, uint32_t bits, uint32_t usage, DibInfo& di) {
    uint32_t hsz = g.rd(bmi);
    if (hsz == 12) {
        di.w = g.rw(bmi + 4);
        di.h = (int16_t)g.rw(bmi + 6);
        di.bpp = g.rw(bmi + 10);
    } else {
        di.w = (int32_t)g.rd(bmi + 4);
        di.h = (int32_t)g.rd(bmi + 8);
        di.bpp = g.rw(bmi + 14);
        di.compression = g.rd(bmi + 16);
    }
    di.topDown = di.h < 0;
    di.h = abs(di.h);
    if (di.bpp != 1 && di.bpp != 4 && di.bpp != 8 && di.bpp != 24 && di.bpp != 16 && di.bpp != 32) return false;
    di.stride = ((di.w * di.bpp + 31) / 32) * 4;
    di.dst = surfOf(dc);
    di.dc = dc;
    if (di.bpp == 16 && di.compression == 3 && g.rd(bmi + hsz) == 0xf800) di.fmt16 = PxFmt::Rgb565;  // BI_BITFIELDS
    int ncolors = 0;
    if (di.bpp <= 8) {
        uint32_t used = hsz >= 36 ? g.rd(bmi + 32) : 0;
        ncolors = used ? (int)used : (1 << di.bpp);
    }
    uint32_t ct = bmi + hsz;
    di.colorMap.assign(256, 0);
    for (int i = 0; i < ncolors && i < 256; i++) {
        if (usage == 1) {  // DIB_PAL_COLORS
            uint16_t idx = g.rw(ct + 2 * i);
            di.colorMap[i] = di.dst.ok() ? colorToPixel(dc, di.dst, 0x01000000u | idx) : 0;
        } else {
            int sz = hsz == 12 ? 3 : 4;
            uint8_t b = g.rb(ct + sz * i), gg = g.rb(ct + sz * i + 1), r = g.rb(ct + sz * i + 2);
            if (!di.dst.ok()) continue;
            if (di.dst.trueColor() || di.dst.mono) di.colorMap[i] = packRGB(di.dst.fmt, r, gg, b);
            else if (di.dst.ctab && !di.dst.ctab->empty()) di.colorMap[i] = nearestInTable(*di.dst.ctab, r, gg, b);
            else {
                auto& sp = g_sys.syspal[i];
                di.colorMap[i] = (sp[0] == r && sp[1] == gg && sp[2] == b) ? (uint32_t)i : nearestSysColor(r, gg, b);
            }
        }
    }
    di.bits = bits;
    return true;
}

static uint32_t dibPixel(DC* dc, const DibInfo& di, int x, int y, bool& valid) {
    if (x < 0 || y < 0 || x >= di.w || y >= di.h) { valid = false; return 0; }
    int row = di.topDown ? y : di.h - 1 - y;
    uint32_t a = di.bits + (uint32_t)row * di.stride;
    int r, gg, b;
    switch (di.bpp) {
        case 8: return di.colorMap[g.rb(a + x)];
        case 4: { uint8_t v = g.rb(a + x / 2); return di.colorMap[(x & 1) ? (v & 15) : (v >> 4)]; }
        case 1: { uint8_t v = g.rb(a + x / 8); return di.colorMap[(v >> (7 - (x & 7))) & 1]; }
        case 24: case 32: {
            uint32_t p = a + (uint32_t)x * (di.bpp / 8);
            r = g.rb(p + 2); gg = g.rb(p + 1); b = g.rb(p);
            break;
        }
        case 16: {
            uint16_t v = g.rw(a + x * 2);
            Surf t;
            t.fmt = di.fmt16;
            if (di.dst.fmt == di.fmt16) return v;
            unpackRGB(t, v, r, gg, b);
            break;
        }
        default: return 0;
    }
    if (di.dst.trueColor()) return packRGB(di.dst.fmt, r, gg, b);
    return colorToPixel(dc, di.dst, (uint32_t)(r | (gg << 8) | (b << 16)));
}

// ---------------------------------------------------------------------------
// window visibility
Region visibleRegion(Wnd* w, bool client) {
    Region r(client ? w->cr : w->wr);
    if (!isVisible(w)) return Region();
    Wnd* cur = w;
    while (cur->parent && (cur->style & WS_CHILD)) {
        Wnd* p = wndGet(cur->parent);
        if (!p) break;
        r = r.intersect(p->cr);
        if (cur->style & WS_CLIPSIBLINGS) {
            for (uint16_t sh : p->children) {
                if (sh == cur->h) break;
                Wnd* sw = wndGet(sh);
                if (sw && isVisible(sw)) r = r.subtract(sw->wr);
            }
        }
        cur = p;
    }
    Wnd* desk = wndGet(g_sys.desktop);
    if (desk) {
        for (uint16_t sh : desk->children) {
            if (sh == cur->h) break;
            Wnd* sw = wndGet(sh);
            if (sw && isVisible(sw)) r = r.subtract(sw->wr);
        }
    }
    if (client || (w->style & WS_CLIPCHILDREN)) {
        for (uint16_t ch : w->children) {
            Wnd* cw = wndGet(ch);
            if (cw && isVisible(cw) && (w->style & WS_CLIPCHILDREN)) r = r.subtract(cw->wr);
        }
    }
    return r.intersect(Rect(0, 0, Sys::W, Sys::H));
}

void invertRectDC(DC* dc, const Rect& r) {
    Surf s = surfOf(dc);
    if (s.ok()) fillSurf(s, r.offset(s.ox, s.oy), 0, 6);
}

void scrollDC(DC* dc, int dx, int dy, const Rect& scroll, const Rect& clip) {
    Surf s = surfOf(dc);
    if (!s.ok()) return;
    Rect src = scroll.offset(s.ox, s.oy);
    Rect cl = clip.offset(s.ox, s.oy);
    Rect dst = src.offset(dx, dy).inter(cl);
    std::vector<uint32_t> copy((size_t)s.w * s.h);
    for (int y = 0; y < s.h; y++)
        for (int x = 0; x < s.w; x++) copy[(size_t)y * s.w + x] = s.get(x, y);
    for (int y = dst.t; y < dst.b; y++)
        for (int x = dst.l; x < dst.r; x++) {
            int sx = x - dx, sy = y - dy;
            if (!src.contains(sx, sy) || sx < 0 || sy < 0 || sx >= s.w || sy >= s.h || x < 0 || y < 0 || x >= s.w || y >= s.h) continue;
            if (!s.clip.contains(x, y)) continue;
            s.put(x, y, copy[(size_t)sy * s.w + sx]);
        }
}

// ---------------------------------------------------------------------------
// API
static uint16_t selectObject(DC* dc, uint16_t h) {
    GdiObj* o = gdiGetAny(h);
    if (!dc || !o) return 0;
    uint16_t old = 0;
    switch (o->type) {
        case GdiType::Pen: old = dc->pen; dc->pen = h; break;
        case GdiType::Brush: old = dc->brush; dc->brush = h; break;
        case GdiType::Font: old = dc->font; dc->font = h; break;
        case GdiType::Bitmap: {
            if (!dc->memory) return 0;
            GdiObj* ob = gdiGet(dc->bitmap, GdiType::Bitmap);
            if (ob) ob->selectedIn = 0;
            old = dc->bitmap;
            dc->bitmap = h;
            o->selectedIn = dc->h;
            break;
        }
        case GdiType::Region: {
            dc->hasClip = true;
            dc->clip = o->rgn;
            return 2;  // SIMPLEREGION
        }
        default: return 0;
    }
    return old;
}

static void writeTextMetrics(uint32_t p, FontInst* f) {
    uint8_t tm[56] = {};
    auto put = [&](int o, int v) { memcpy(&tm[o], &v, 4); };
    put(0, f->height);
    put(4, f->ascent);
    put(8, f->descent);
    put(12, f->intLeading);
    put(16, f->extLeading);
    put(20, f->avgWidth);
    put(24, f->maxWidth);
    put(28, f->weight);
    put(32, 0);
    put(36, 96);
    put(40, 96);
    tm[44] = 32;
    tm[45] = 255;
    tm[46] = 31;
    tm[47] = 32;
    tm[48] = f->italic;
    tm[49] = f->underline;
    tm[50] = f->strike;
    tm[51] = (uint8_t)(f->pitchFamily | 0x06);
    tm[52] = 0;
    g.wrbuf(p, tm, 56);
}

static uint16_t newRegion(const Region& r) {
    auto o = std::make_unique<GdiObj>();
    o->type = GdiType::Region;
    o->rgn = r;
    return gdiAdd(std::move(o));
}

// bpp 1 (one byte per pixel), 8, 16 (565 when rgb565, else 555), 24 or 32
static uint16_t newBitmap(int w, int h, int bpp, bool rgb565 = true) {
    auto o = std::make_unique<GdiObj>();
    o->type = GdiType::Bitmap;
    o->bw = std::max(w, 1);
    o->bh = std::max(h, 1);
    o->bpp = (bpp == 1 || bpp == 16 || bpp == 24 || bpp == 32) ? bpp : 8;
    o->rgb565 = rgb565;
    int bypp = o->bpp == 32 ? 4 : o->bpp == 24 ? 3 : o->bpp == 16 ? 2 : 1;
    o->bits.assign((size_t)o->bw * o->bh * bypp, 0);
    return gdiAdd(std::move(o));
}

// Creates a DIB section whose pixels live in guest memory: 8-bit with a colour table, or 16-bit (555, or
// 565 with BI_BITFIELDS), 24- or 32-bit.
uint16_t createDibSection(DC* dc, uint32_t bmi, uint32_t usage, uint32_t* bitsOut) {
    int w = (int32_t)g.rd(bmi + 4), h = (int32_t)g.rd(bmi + 8), bpp = g.rw(bmi + 14);
    uint32_t compression = g.rd(bmi + 16);
    if (w <= 0 || h == 0) return 0;
    bool topDown = h < 0;
    h = abs(h);
    if (bpp != 8 && bpp != 16 && bpp != 24 && bpp != 32) {
        emu::log("CreateDIBSection: %d bpp not supported, treated as 8", bpp);
        bpp = 8;
    }
    int stride = ((w * bpp + 31) / 32) * 4;
    uint32_t mem = emu::alloc((uint32_t)stride * h);
    auto o = std::make_unique<GdiObj>();
    o->type = GdiType::Bitmap;
    o->bw = w;
    o->bh = h;
    o->bpp = bpp;
    uint32_t hsz = g.rd(bmi);
    o->rgb565 = bpp == 16 && compression == 3 && g.rd(bmi + hsz) == 0xf800;
    o->guestBits = topDown ? mem : mem + (uint32_t)stride * (h - 1);
    o->guestPitch = topDown ? stride : -stride;
    if (bpp == 8) {
        uint32_t used = hsz >= 36 ? g.rd(bmi + 32) : 0;
        int n = used ? (int)std::min<uint32_t>(used, 256) : 256;
        o->colorTable.resize(256, {0, 0, 0});
        for (int i = 0; i < n; i++) {
            if (usage == 1) {
                GdiObj* p = dcPalette(dc);
                uint16_t idx = g.rw(bmi + hsz + 2 * i);
                if (idx < p->pal.size()) o->colorTable[i] = {p->pal[idx][0], p->pal[idx][1], p->pal[idx][2]};
            } else {
                uint32_t c = bmi + hsz + 4 * i;
                o->colorTable[i] = {g.rb(c + 2), g.rb(c + 1), g.rb(c)};
            }
        }
    }
    if (bitsOut) *bitsOut = mem;
    return gdiAdd(std::move(o));
}

// A memory DC drawing straight into a DirectDraw surface's pixels (IDirectDrawSurface::GetDC).
uint16_t dcForSurface(uint32_t bits, int w, int h, int pitch, int bpp, uint16_t& bitmap) {
    if (!bitmap || !gdiGet(bitmap, GdiType::Bitmap)) {
        auto o = std::make_unique<GdiObj>();
        o->type = GdiType::Bitmap;
        o->stock = true;  // owned by the surface
        bitmap = gdiAdd(std::move(o));
    }
    GdiObj* o = gdiGet(bitmap, GdiType::Bitmap);
    o->bw = w;
    o->bh = h;
    o->bpp = bpp;
    o->guestBits = bits;
    o->guestPitch = pitch;
    uint16_t hdc = dcCreateMemory();
    DC* dc = dcGet(hdc);
    dc->bitmap = bitmap;
    o->selectedIn = hdc;
    return hdc;
}

// Converts the bits of a bitmap to the base address of its pixel memory (for DeleteObject).
static void freeBitmapMemory(GdiObj* o) {
    if (!o || !o->guestBits) return;
    uint32_t base = o->guestPitch >= 0 ? o->guestBits : o->guestBits - (uint32_t)(-o->guestPitch) * (o->bh - 1);
    emu::free(base);
    o->guestBits = 0;
}

void registerGdi32() {
    using emu::Call;
    auto G = [](const char* name, int argc, emu::ApiFn fn) { emu::defineApi("GDI32.dll", name, argc, std::move(fn)); };

    G("SetBkColor", 2, [](Call& c) -> uint32_t { DC* dc = dcGet(c.a(0)); if (!dc) return 0xffffffffu; uint32_t o = dc->bkColor; dc->bkColor = c.a(1); return o; });
    G("GetBkColor", 1, [](Call& c) -> uint32_t { DC* dc = dcGet(c.a(0)); return dc ? dc->bkColor : 0; });
    G("SetBkMode", 2, [](Call& c) -> uint32_t { DC* dc = dcGet(c.a(0)); if (!dc) return 0; uint32_t o = dc->bkMode; dc->bkMode = c.i(1); return o; });
    G("GetBkMode", 1, [](Call& c) -> uint32_t { DC* dc = dcGet(c.a(0)); return dc ? dc->bkMode : 0; });
    G("SetROP2", 2, [](Call& c) -> uint32_t { DC* dc = dcGet(c.a(0)); if (!dc) return 0; uint32_t o = dc->rop2; dc->rop2 = c.i(1); return o; });
    G("SetTextColor", 2, [](Call& c) -> uint32_t { DC* dc = dcGet(c.a(0)); if (!dc) return 0xffffffffu; uint32_t o = dc->textColor; dc->textColor = c.a(1); return o; });
    G("GetTextColor", 1, [](Call& c) -> uint32_t { DC* dc = dcGet(c.a(0)); return dc ? dc->textColor : 0; });
    G("SetTextAlign", 2, [](Call& c) -> uint32_t { DC* dc = dcGet(c.a(0)); if (!dc) return 0xffffffffu; uint32_t o = dc->textAlign; dc->textAlign = (uint16_t)c.a(1); return o; });
    G("SetStretchBltMode", 2, [](Call&) -> uint32_t { return 1; });
    G("SetMapMode", 2, [](Call&) -> uint32_t { return 1; });
    G("GdiFlush", 0, [](Call&) -> uint32_t { return 1; });
    G("LineTo", 3, [](Call& c) -> uint32_t {
        DC* dc = dcGet(c.a(0));
        int x = c.i(1), y = c.i(2);
        if (!dc) return 0;
        Surf s = surfOf(dc);
        if (s.ok()) penLine(dc, s, dc->curX, dc->curY, x, y);
        dc->curX = x; dc->curY = y;
        return 1;
    });
    G("MoveToEx", 4, [](Call& c) -> uint32_t {
        DC* dc = dcGet(c.a(0));
        if (!dc) return 0;
        if (c.a(3)) { g.wd(c.a(3), (uint32_t)dc->curX); g.wd(c.a(3) + 4, (uint32_t)dc->curY); }
        dc->curX = c.i(1); dc->curY = c.i(2);
        return 1;
    });
    G("Polyline", 3, [](Call& c) -> uint32_t {
        DC* dc = dcGet(c.a(0));
        uint32_t p = c.a(1);
        int n = c.i(2);
        if (!dc) return 0;
        Surf s = surfOf(dc);
        for (int i = 0; s.ok() && i + 1 < n; i++)
            penLine(dc, s, (int32_t)g.rd(p + 8 * i), (int32_t)g.rd(p + 8 * i + 4), (int32_t)g.rd(p + 8 * i + 8), (int32_t)g.rd(p + 8 * i + 12));
        return 1;
    });
    G("Polygon", 3, [](Call& c) -> uint32_t {
        DC* dc = dcGet(c.a(0));
        uint32_t p = c.a(1);
        int n = c.i(2);
        if (!dc || n < 2) return 0;
        std::vector<std::pair<int, int>> v;
        for (int i = 0; i < n; i++) v.push_back({(int32_t)g.rd(p + 8 * i), (int32_t)g.rd(p + 8 * i + 4)});
        Surf s = surfOf(dc);
        if (!s.ok()) return 1;
        fillRegionSurf(dc, s, Region::polygon(v, false), dc->brush);
        for (int i = 0; i < n; i++) penLine(dc, s, v[i].first, v[i].second, v[(i + 1) % n].first, v[(i + 1) % n].second);
        return 1;
    });
    auto shape = [](int kind) {
        return [kind](Call& c) -> uint32_t {
            DC* dc = dcGet(c.a(0));
            int l = c.i(1), t = c.i(2), r = c.i(3), b = c.i(4);
            int ew = 0, eh = 0;
            if (kind == 2) { ew = c.i(5); eh = c.i(6); }
            if (!dc) return 0;
            if (r < l) std::swap(l, r);
            if (b < t) std::swap(t, b);
            Surf s = surfOf(dc);
            if (!s.ok()) return 1;
            Rect rc(l, t, r, b);
            GdiObj* pen = gdiGet(dc->pen, GdiType::Pen);
            bool hasPen = pen && pen->penStyle != 5;
            if (kind == 0) {
                Rect inner = hasPen ? rc.inflate(-1) : rc;
                fillRegionSurf(dc, s, Region(inner), dc->brush);
                if (hasPen) {
                    penLine(dc, s, l, t, r - 1, t);
                    penLine(dc, s, r - 1, t, r - 1, b - 1);
                    penLine(dc, s, r - 1, b - 1, l, b - 1);
                    penLine(dc, s, l, b - 1, l, t);
                }
            } else {
                Region rg = kind == 1 ? Region::ellipse(rc) : Region::roundRect(rc, ew, eh);
                fillRegionSurf(dc, s, rg, dc->brush);
                if (hasPen) outlineRegion(dc, s, rg);
            }
            return 1;
        };
    };
    G("Rectangle", 5, shape(0));
    G("Ellipse", 5, shape(1));
    G("RoundRect", 7, shape(2));
    G("TextOutA", 5, [](Call& c) -> uint32_t {
        DC* dc = dcGet(c.a(0));
        if (!dc) return 0;
        textOutDC(dc, c.i(1), c.i(2), g.strn(c.a(3), c.i(4)));
        return 1;
    });
    G("ExtTextOutA", 8, [](Call& c) -> uint32_t {
        DC* dc = dcGet(c.a(0));
        int x = c.i(1), y = c.i(2);
        uint32_t opts = c.a(3), prc = c.a(4), sp = c.a(5);
        int n = c.i(6);
        if (!dc) return 0;
        std::string s = sp ? g.strn(sp, n) : std::string();
        Rect rc;
        if (prc) rc = readRect(prc);
        int saveMode = dc->bkMode;
        bool saveClip = dc->hasClip;
        Region saveRgn = dc->clip;
        if ((opts & 4) && prc) {  // ETO_CLIPPED
            Region cr(rc);
            dc->clip = dc->hasClip ? dc->clip.intersect(cr) : cr;
            dc->hasClip = true;
        }
        if ((opts & 2) && prc) {  // ETO_OPAQUE
            Surf sf = surfOf(dc);
            if (sf.ok()) fillSurf(sf, rc.offset(sf.ox, sf.oy), colorToPixel(dc, sf, dc->bkColor));
            dc->bkMode = 1;
        }
        if (!s.empty()) textOutDC(dc, x, y, s);
        dc->bkMode = saveMode;
        dc->hasClip = saveClip;
        dc->clip = saveRgn;
        return 1;
    });
    G("PatBlt", 6, [](Call& c) -> uint32_t {
        DC* dc = dcGet(c.a(0));
        if (!dc) return 0;
        blitInto(dc, c.i(1), c.i(2), c.i(3), c.i(4), c.a(5), [](int, int, bool&) -> uint32_t { return 0; }, 0, 0, 0, 0, false);
        return 1;
    });
    auto stretch = [](Call& c, bool isStretch) -> uint32_t {
        DC* dst = dcGet(c.a(0));
        int dx = c.i(1), dy = c.i(2), w = c.i(3), h = c.i(4);
        DC* src = dcGet(c.a(5));
        int sx = c.i(6), sy = c.i(7);
        int sw = isStretch ? c.i(8) : w, sh = isStretch ? c.i(9) : h;
        uint32_t rop = c.a(isStretch ? 10 : 8);
        if (!dst) return 0;
        uint8_t code = (uint8_t)(rop >> 16);
        if (!usesSource(code) || !src) {
            blitInto(dst, dx, dy, w, h, rop, [](int, int, bool&) -> uint32_t { return 0; }, 0, 0, 0, 0, false);
            return 1;
        }
        Surf ss = surfOf(src);
        Surf ds = surfOf(dst);
        if (!ss.ok() || !ds.ok()) return 0;
        PixelConv cv;
        setupConv(cv, ss, src, ds, dst);
        int aw = std::max(1, std::abs(sw)), ah = std::max(1, std::abs(sh));
        if (src != dst && ss.px != ds.px) {
            // straight from the source surface
            blitInto(dst, dx, dy, w, h, rop, [&](int x, int y, bool& valid) -> uint32_t {
                int px = sx + x + ss.ox, py = sy + y + ss.oy;
                if (px < 0 || py < 0 || px >= ss.w || py >= ss.h) { valid = false; return 0; }
                return cv(ss.get(px, py));
            }, aw, ah, 0, 0, true);
            return 1;
        }
        // same surface: copy the source first (source and destination may overlap)
        std::vector<uint32_t> tmp((size_t)aw * ah);
        std::vector<uint8_t> ok((size_t)aw * ah);
        for (int y = 0; y < ah; y++)
            for (int x = 0; x < aw; x++) {
                int px = sx + x + ss.ox, py = sy + y + ss.oy;
                bool v = px >= 0 && py >= 0 && px < ss.w && py < ss.h;
                tmp[(size_t)y * aw + x] = v ? cv(ss.get(px, py)) : 0;
                ok[(size_t)y * aw + x] = v;
            }
        blitInto(dst, dx, dy, w, h, rop, [&](int x, int y, bool& valid) -> uint32_t {
            if (x < 0 || y < 0 || x >= aw || y >= ah) { valid = false; return 0; }
            valid = ok[(size_t)y * aw + x];
            return tmp[(size_t)y * aw + x];
        }, aw, ah, 0, 0, true);
        return 1;
    };
    G("BitBlt", 9, [stretch](Call& c) { return stretch(c, false); });
    G("StretchBlt", 11, [stretch](Call& c) { return stretch(c, true); });
    G("StretchDIBits", 13, [](Call& c) -> uint32_t {
        DC* dc = dcGet(c.a(0));
        int xd = c.i(1), yd = c.i(2), wd = c.i(3), hd = c.i(4);
        int xs = c.i(5), ys = c.i(6), ws = c.i(7), hs = c.i(8);
        uint32_t bits = c.a(9), bmi = c.a(10), usage = c.a(11), rop = c.a(12);
        DibInfo di;
        if (!dc || !parseDib(dc, bmi, bits, usage, di)) return 0;
        int srcTop = di.topDown ? ys : di.h - ys - hs;
        blitInto(dc, xd, yd, wd, hd, rop, [&](int x, int y, bool& valid) { return dibPixel(dc, di, x, y, valid); }, ws, hs, xs,
                 srcTop, true);
        return (uint32_t)hs;
    });
    G("SetDIBitsToDevice", 12, [](Call& c) -> uint32_t {
        DC* dc = dcGet(c.a(0));
        int xd = c.i(1), yd = c.i(2), w = c.i(3), h = c.i(4), xs = c.i(5), ys = c.i(6);
        uint32_t start = c.a(7), lines = c.a(8), bits = c.a(9), bmi = c.a(10), usage = c.a(11);
        DibInfo di;
        if (!dc || !parseDib(dc, bmi, bits, usage, di)) return 0;
        (void)start;
        int srcTop = di.topDown ? ys : di.h - ys - h;
        blitInto(dc, xd, yd, w, h, 0xcc0020, [&](int x, int y, bool& valid) { return dibPixel(dc, di, x, y, valid); }, w, h, xs,
                 srcTop, true);
        return lines;
    });
    G("CreateDIBSection", 6, [](Call& c) -> uint32_t {
        DC* dc = dcGet(c.a(0));
        uint32_t bits = 0;
        uint16_t h = createDibSection(dc, c.a(1), c.a(2), &bits);
        if (c.a(3)) g.wd(c.a(3), bits);
        return h;
    });
    G("SetDIBColorTable", 4, [](Call& c) -> uint32_t {
        DC* dc = dcGet(c.a(0));
        GdiObj* bm = dcBitmap(dc);
        uint32_t start = c.a(1), n = c.a(2), p = c.a(3);
        if (!bm || bm->colorTable.empty()) return 0;
        for (uint32_t i = 0; i < n && start + i < bm->colorTable.size(); i++)
            bm->colorTable[start + i] = {g.rb(p + 4 * i + 2), g.rb(p + 4 * i + 1), g.rb(p + 4 * i)};
        return n;
    });
    G("FillRgn", 3, [](Call& c) -> uint32_t {
        DC* dc = dcGet(c.a(0));
        GdiObj* r = gdiGet((uint16_t)c.a(1), GdiType::Region);
        if (!dc || !r) return 0;
        Surf s = surfOf(dc);
        if (s.ok()) fillRegionSurf(dc, s, r->rgn, c.a(2));
        return 1;
    });
    G("SelectClipRgn", 2, [](Call& c) -> uint32_t {
        DC* dc = dcGet(c.a(0));
        if (!dc) return 0;
        GdiObj* r = gdiGet((uint16_t)c.a(1), GdiType::Region);
        if (!r) { dc->hasClip = false; dc->clip = Region(); return 1; }
        dc->hasClip = true;
        dc->clip = r->rgn;
        return r->rgn.rects.size() <= 1 ? 2 : 3;
    });
    G("IntersectClipRect", 5, [](Call& c) -> uint32_t {
        DC* dc = dcGet(c.a(0));
        if (!dc) return 0;
        Rect r(c.i(1), c.i(2), c.i(3), c.i(4));
        dc->clip = dc->hasClip ? dc->clip.intersect(r) : Region(r);
        dc->hasClip = true;
        return 2;
    });
    G("GetClipBox", 2, [](Call& c) -> uint32_t {
        DC* dc = dcGet(c.a(0));
        if (!dc) return 0;
        Surf s = surfOf(dc);
        writeRect(c.a(1), s.clip.bounds().offset(-s.ox, -s.oy));
        return 2;
    });
    G("SelectObject", 2, [](Call& c) -> uint32_t { return selectObject(dcGet(c.a(0)), (uint16_t)c.a(1)); });
    G("GetCurrentObject", 2, [](Call& c) -> uint32_t {
        DC* dc = dcGet(c.a(0));
        if (!dc) return 0;
        switch (c.a(1)) { case 1: return dc->pen; case 2: return dc->brush; case 5: return dc->palette; case 6: return dc->font; case 7: return dc->bitmap; }
        return 0;
    });
    G("CreateBitmap", 5, [](Call& c) -> uint32_t {
        int w = c.i(0), h = c.i(1), planes = c.i(2), bpp = c.i(3);
        uint32_t bits = c.a(4);
        uint16_t hb = newBitmap(w, h, planes * bpp, false);
        GdiObj* o = gdiGet(hb, GdiType::Bitmap);
        if (bits) {
            if (o->bpp == 1) {
                int stride = ((o->bw + 15) / 16) * 2;
                for (int y = 0; y < o->bh; y++)
                    for (int x = 0; x < o->bw; x++) o->bits[y * o->bw + x] = (g.rb(bits + y * stride + x / 8) >> (7 - (x & 7))) & 1;
            } else {
                int bypp = o->bpp == 32 ? 4 : o->bpp == 24 ? 3 : o->bpp == 16 ? 2 : 1;
                int stride = (o->bw * bypp + 1) & ~1;
                for (int y = 0; y < o->bh; y++) g.rdbuf(bits + (uint32_t)(y * stride), &o->bits[(size_t)y * o->bw * bypp], (size_t)o->bw * bypp);
            }
        }
        return hb;
    });
    G("CreateCompatibleBitmap", 3, [](Call& c) -> uint32_t {
        DC* dc = dcGet(c.a(0));
        GdiObj* bm = dcBitmap(dc);
        // like the selected bitmap of a memory DC; otherwise like the 16-bit (565) display
        uint16_t hb = bm ? newBitmap(c.i(1), c.i(2), bm->bpp, bm->rgb565) : newBitmap(c.i(1), c.i(2), 16, true);
        if (bm && !bm->colorTable.empty()) gdiGet(hb, GdiType::Bitmap)->colorTable = bm->colorTable;
        return hb;
    });
    G("CreateCompatibleDC", 1, [](Call&) -> uint32_t { return dcCreateMemory(); });
    G("CreateRectRgn", 4, [](Call& c) -> uint32_t { return newRegion(Region(Rect(c.i(0), c.i(1), c.i(2), c.i(3)))); });
    G("CreateRectRgnIndirect", 1, [](Call& c) -> uint32_t { return newRegion(Region(readRect(c.a(0)))); });
    G("CreateEllipticRgn", 4, [](Call& c) -> uint32_t { return newRegion(Region::ellipse(Rect(c.i(0), c.i(1), c.i(2), c.i(3)))); });
    G("CreateRoundRectRgn", 6, [](Call& c) -> uint32_t { return newRegion(Region::roundRect(Rect(c.i(0), c.i(1), c.i(2), c.i(3)), c.i(4), c.i(5))); });
    G("CreatePolygonRgn", 3, [](Call& c) -> uint32_t {
        uint32_t pts = c.a(0);
        int n = c.i(1);
        std::vector<std::pair<int, int>> v;
        for (int i = 0; i < n; i++) v.push_back({(int32_t)g.rd(pts + 8 * i), (int32_t)g.rd(pts + 8 * i + 4)});
        return newRegion(Region::polygon(v, c.i(2) == 2));
    });
    G("CombineRgn", 4, [](Call& c) -> uint32_t {
        GdiObj* d = gdiGet((uint16_t)c.a(0), GdiType::Region);
        GdiObj* a = gdiGet((uint16_t)c.a(1), GdiType::Region);
        GdiObj* b = gdiGet((uint16_t)c.a(2), GdiType::Region);
        if (!d || !a) return 0;
        Region r;
        switch (c.a(3)) {
            case 1: r = b ? a->rgn.intersect(b->rgn) : a->rgn; break;
            case 2: r = b ? a->rgn.unite(b->rgn) : a->rgn; break;
            case 3: r = b ? a->rgn.subtract(b->rgn).unite(b->rgn.subtract(a->rgn)) : a->rgn; break;
            case 4: r = b ? a->rgn.subtract(b->rgn) : a->rgn; break;
            default: r = a->rgn; break;
        }
        d->rgn = r;
        return r.empty() ? 1 : (r.rects.size() == 1 ? 2 : 3);
    });
    G("CreateFontIndirectA", 1, [](Call& c) -> uint32_t {
        uint8_t lf[60];
        g.rdbuf(c.a(0), lf, 60);
        {
            int32_t h, w;
            memcpy(&h, lf, 4);
            memcpy(&w, lf + 16, 4);
            emu::log("CreateFontIndirect '%.32s' height %d weight %d italic %d charset %d", (const char*)lf + 28, h, w, lf[20], lf[23]);
        }
        auto o = std::make_unique<GdiObj>();
        o->type = GdiType::Font;
        o->logfont = lf32to16(lf);
        o->font = fontCreate(o->logfont.data());
        return gdiAdd(std::move(o));
    });
    G("CreateFontA", 14, [](Call& c) -> uint32_t {
        uint8_t lf[60] = {};
        for (int i = 0; i < 5; i++) { uint32_t v = c.a(i); memcpy(&lf[4 * i], &v, 4); }
        for (int i = 0; i < 8; i++) lf[20 + i] = (uint8_t)c.a(5 + i);
        std::string face = g.str(c.a(13));
        strncpy((char*)&lf[28], face.c_str(), 31);
        auto o = std::make_unique<GdiObj>();
        o->type = GdiType::Font;
        o->logfont = lf32to16(lf);
        o->font = fontCreate(o->logfont.data());
        return gdiAdd(std::move(o));
    });
    G("CreatePen", 3, [](Call& c) -> uint32_t {
        auto o = std::make_unique<GdiObj>();
        o->type = GdiType::Pen;
        o->penStyle = c.i(0);
        o->penWidth = std::max(c.i(1), 1);
        o->color = c.a(2);
        return gdiAdd(std::move(o));
    });
    G("CreateSolidBrush", 1, [](Call& c) -> uint32_t {
        auto o = std::make_unique<GdiObj>();
        o->type = GdiType::Brush;
        o->color = c.a(0);
        return gdiAdd(std::move(o));
    });
    G("CreateHatchBrush", 2, [](Call& c) -> uint32_t {
        auto o = std::make_unique<GdiObj>();
        o->type = GdiType::Brush;
        o->color = c.a(1);
        return gdiAdd(std::move(o));
    });
    G("DeleteDC", 1, [](Call& c) -> uint32_t { dcRelease((uint16_t)c.a(0)); return 1; });
    G("DeleteObject", 1, [](Call& c) -> uint32_t {
        uint16_t h = (uint16_t)c.a(0);
        GdiObj* o = gdiGetAny(h);
        if (!o || o->stock) return o ? 1 : 0;
        if (o->type == GdiType::Bitmap && o->selectedIn) return 0;
        freeBitmapMemory(o);
        g_sys.objs.erase(h);
        return 1;
    });
    G("GetObjectA", 3, [](Call& c) -> uint32_t {
        GdiObj* o = gdiGetAny((uint16_t)c.a(0));
        uint32_t n = c.a(1), p = c.a(2);
        if (!o) return 0;
        switch (o->type) {
            case GdiType::Bitmap: {
                uint8_t b[24] = {};
                int bypp = o->bpp == 32 ? 4 : o->bpp == 24 ? 3 : o->bpp == 16 ? 2 : 1;
                int32_t w = o->bw, h = o->bh, stride = o->bpp == 1 ? ((o->bw + 15) / 16) * 2 : (o->guestBits ? std::abs(o->guestPitch) : ((o->bw * bypp + 1) & ~1));
                memcpy(&b[4], &w, 4); memcpy(&b[8], &h, 4); memcpy(&b[12], &stride, 4);
                b[16] = 1; b[18] = (uint8_t)o->bpp;
                uint32_t bits = o->guestBits ? (o->guestPitch >= 0 ? o->guestBits : o->guestBits - (uint32_t)(-o->guestPitch) * (o->bh - 1)) : 0;
                memcpy(&b[20], &bits, 4);
                if (p) g.wrbuf(p, b, std::min<uint32_t>(n, 24));
                return 24;
            }
            case GdiType::Palette: if (p && n >= 2) g.ww(p, (uint16_t)o->pal.size()); return 2;
            case GdiType::Font: {
                uint8_t lf[60];
                lf16to32(o->logfont.data(), lf);
                if (p) g.wrbuf(p, lf, std::min<uint32_t>(n, 60));
                return 60;
            }
            case GdiType::Brush: if (p && n >= 12) { g.wd(p, o->brushStyle == 1 ? 1 : 0); g.wd(p + 4, o->color); g.wd(p + 8, 0); } return 12;
            case GdiType::Pen: if (p && n >= 16) { g.wd(p, (uint32_t)o->penStyle); g.wd(p + 4, (uint32_t)o->penWidth); g.wd(p + 8, 0); g.wd(p + 12, o->color); } return 16;
            default: return 0;
        }
    });
    G("GetObjectType", 1, [](Call& c) -> uint32_t {
        uint16_t h = (uint16_t)c.a(0);
        if (dcGet(h)) return dcGet(h)->memory ? 10 : 3;
        GdiObj* o = gdiGetAny(h);
        if (!o) return 0;
        switch (o->type) { case GdiType::Pen: return 1; case GdiType::Brush: return 2; case GdiType::Palette: return 5; case GdiType::Font: return 6; case GdiType::Bitmap: return 7; case GdiType::Region: return 8; }
        return 0;
    });
    G("GetPixel", 3, [](Call& c) -> uint32_t {
        DC* dc = dcGet(c.a(0));
        Surf s = surfOf(dc);
        int x = c.i(1) + s.ox, y = c.i(2) + s.oy;
        if (!s.ok() || x < 0 || y < 0 || x >= s.w || y >= s.h) return 0xffffffffu;
        int r, g_, b;
        unpackRGB(s, s.get(x, y), r, g_, b);
        return (uint32_t)(r | (g_ << 8) | (b << 16));
    });
    G("ExtFloodFill", 5, [](Call& c) -> uint32_t {  // (hdc, x, y, color, type): fills with the DC's brush
        DC* dc = dcGet(c.a(0));
        Surf s = surfOf(dc);
        GdiObj* br = dc ? gdiGet(dc->brush, GdiType::Brush) : nullptr;
        int x0 = c.i(1) + s.ox, y0 = c.i(2) + s.oy;
        if (!s.ok() || !br || x0 < 0 || y0 < 0 || x0 >= s.w || y0 >= s.h) return 0;
        uint32_t ref = colorToPixel(dc, s, c.a(3)), fill = brushPixel(dc, s, br);
        bool surface = c.a(4) == 1;  // FLOODFILLSURFACE: fill while == color; FLOODFILLBORDER: until color
        auto inside = [&](int x, int y) { uint32_t v = s.get(x, y); return surface ? v == ref : v != ref; };
        if (!inside(x0, y0) || s.get(x0, y0) == fill) return 0;
        std::vector<uint8_t> seen((size_t)s.w * s.h, 0);
        std::vector<std::pair<int, int>> st{{x0, y0}};
        while (!st.empty()) {
            auto [x, y] = st.back();
            st.pop_back();
            if (x < 0 || y < 0 || x >= s.w || y >= s.h || seen[(size_t)y * s.w + x] || !inside(x, y)) continue;
            seen[(size_t)y * s.w + x] = 1;
            plot(s, x, y, fill, 13);
            st.push_back({x + 1, y});
            st.push_back({x - 1, y});
            st.push_back({x, y + 1});
            st.push_back({x, y - 1});
        }
        return 1;
    });
    G("GetDIBits", 7, [](Call& c) -> uint32_t {
        emu::log("GetDIBits(bitmap %x, lines %u-%u): not supported", c.a(1), c.a(2), c.a(2) + c.a(3));
        return 0;
    });
    G("SetPixel", 4, [](Call& c) -> uint32_t {
        DC* dc = dcGet(c.a(0));
        Surf s = surfOf(dc);
        if (!s.ok()) return 0xffffffffu;
        plot(s, c.i(1) + s.ox, c.i(2) + s.oy, colorToPixel(dc, s, c.a(3)), 13);
        return c.a(3);
    });
    G("GetDeviceCaps", 2, [](Call& c) -> uint32_t {
        switch (c.i(1)) {
            case 0: return 0x400;
            case 2: return 1;      // TECHNOLOGY: raster display
            case 4: return 208;
            case 6: return 156;
            case 8: return Sys::W;
            case 10: return Sys::H;
            case 12: return 16;    // BITSPIXEL: high colour
            case 14: return 1;     // PLANES
            case 16: return 1;
            case 18: return 5;
            case 20: return 0;
            case 22: return 0;
            case 24: return 0xffffffffu;  // NUMCOLORS: -1 (more than 256)
            case 26: return 0x30;
            case 38: return 0x0001 | 0x0008 | 0x0080 | 0x0200 | 0x0800 | 0x2000;  // RASTERCAPS (no RC_PALETTE)
            case 40: return 36;
            case 42: return 36;
            case 44: return 51;
            case 88: return 96;
            case 90: return 96;
            case 104: return 0;    // SIZEPALETTE
            case 106: return 0;    // NUMRESERVED
            case 108: return 16;   // COLORRES
            case 116: return 60;   // VREFRESH
        }
        return 0;
    });
    G("GetStockObject", 1, [](Call& c) -> uint32_t { return stockObject(c.i(0)); });
    auto extent = [](Call& c) -> uint32_t {
        DC* dc = dcGet(c.a(0));
        std::string s = g.strn(c.a(1), c.i(2));
        FontInst* f = dcFont(dc);
        g.wd(c.a(3), (uint32_t)f->textWidth(s));
        g.wd(c.a(3) + 4, (uint32_t)f->height);
        return 1;
    };
    G("GetTextExtentPointA", 4, extent);
    G("GetTextExtentPoint32A", 4, extent);
    G("GetTextMetricsA", 2, [](Call& c) -> uint32_t { writeTextMetrics(c.a(1), dcFont(dcGet(c.a(0)))); return 1; });
    G("GetTextFaceA", 3, [](Call& c) -> uint32_t {
        FontInst* f = dcFont(dcGet(c.a(0)));
        if (c.a(2)) g.wstr(c.a(2), f->face, c.a(1));
        return (uint32_t)f->face.size();
    });
    G("UnrealizeObject", 1, [](Call&) -> uint32_t { return 1; });
    G("GetNearestColor", 2, [](Call& c) -> uint32_t {
        DC* dc = dcGet(c.a(0));
        Surf s = surfOf(dc);
        if (!s.ok()) return c.a(1) & 0xffffff;
        int r, g_, b;
        unpackRGB(s, colorToPixel(dc, s, c.a(1)), r, g_, b);
        return (uint32_t)(r | (g_ << 8) | (b << 16));
    });
    G("CreatePalette", 1, [](Call& c) -> uint32_t {
        uint32_t p = c.a(0);
        int n = g.rw(p + 2);
        auto o = std::make_unique<GdiObj>();
        o->type = GdiType::Palette;
        for (int i = 0; i < n; i++) o->pal.push_back({g.rb(p + 4 + 4 * i), g.rb(p + 5 + 4 * i), g.rb(p + 6 + 4 * i), g.rb(p + 7 + 4 * i)});
        o->palMap.assign(n, 0);
        for (int i = 0; i < n; i++) o->palMap[i] = nearestSysColor(o->pal[i][0], o->pal[i][1], o->pal[i][2]);
        return gdiAdd(std::move(o));
    });
    G("GetPaletteEntries", 4, [](Call& c) -> uint32_t {
        GdiObj* p = gdiGet((uint16_t)c.a(0), GdiType::Palette);
        int start = c.i(1), n = c.i(2);
        uint32_t out = c.a(3);
        if (!p) return 0;
        if (!out) return (uint32_t)p->pal.size();
        int k = 0;
        for (int i = start; i < start + n && i < (int)p->pal.size(); i++, k++) g.wrbuf(out + 4 * k, p->pal[i].data(), 4);
        return (uint32_t)k;
    });
    G("SetPaletteEntries", 4, [](Call& c) -> uint32_t {
        GdiObj* p = gdiGet((uint16_t)c.a(0), GdiType::Palette);
        int start = c.i(1), n = c.i(2);
        uint32_t src = c.a(3);
        if (!p) return 0;
        int k = 0;
        for (int i = start; i < start + n && i < (int)p->pal.size(); i++, k++)
            p->pal[i] = {g.rb(src + 4 * k), g.rb(src + 4 * k + 1), g.rb(src + 4 * k + 2), g.rb(src + 4 * k + 3)};
        return (uint32_t)k;
    });
    G("AnimatePalette", 4, [](Call& c) -> uint32_t {
        GdiObj* p = gdiGet((uint16_t)c.a(0), GdiType::Palette);
        int start = c.i(1), n = c.i(2);
        uint32_t src = c.a(3);
        if (!p) return 0;
        for (int i = 0; i < n && start + i < (int)p->pal.size(); i++) {
            auto& ent = p->pal[start + i];
            if (!(ent[3] & 1)) continue;  // only PC_RESERVED entries animate
            ent = {g.rb(src + 4 * i), g.rb(src + 4 * i + 1), g.rb(src + 4 * i + 2), ent[3]};
            if (start + i < (int)p->palMap.size()) {
                uint8_t si = p->palMap[start + i];
                if (g_sys.noStatic ? (si >= 1 && si < 255) : (si >= 10 && si < 246)) { g_sys.syspal[si] = {ent[0], ent[1], ent[2]}; g_sys.palChanged = true; }
            }
        }
        return 1;
    });
    G("GetNearestPaletteIndex", 2, [](Call& c) -> uint32_t {
        GdiObj* p = gdiGet((uint16_t)c.a(0), GdiType::Palette);
        uint32_t col = c.a(1);
        if (!p) return 0;
        int r = col & 0xff, gg = (col >> 8) & 0xff, b = (col >> 16) & 0xff;
        int best = 0, bd = 1 << 30;
        for (size_t i = 0; i < p->pal.size(); i++) {
            int dr = p->pal[i][0] - r, dg = p->pal[i][1] - gg, db = p->pal[i][2] - b;
            int d = dr * dr + dg * dg + db * db;
            if (d < bd) { bd = d; best = (int)i; }
        }
        return (uint32_t)best;
    });
    G("GetSystemPaletteEntries", 4, [](Call& c) -> uint32_t {
        int start = c.i(1), n = c.i(2);
        uint32_t out = c.a(3);
        if (!out) return 256;
        for (int i = 0; i < n && start + i < 256; i++) {
            auto& col = g_sys.syspal[start + i];
            uint8_t b4[4] = {col[0], col[1], col[2], 0};
            g.wrbuf(out + 4 * i, b4, 4);
        }
        return (uint32_t)n;
    });
    G("SetSystemPaletteUse", 2, [](Call& c) -> uint32_t {
        uint32_t old = g_sys.noStatic ? 2 : 1;
        g_sys.noStatic = c.a(1) == 2;
        if (!g_sys.noStatic) setStaticColors();
        g_sys.palChanged = true;
        return old;
    });
    G("GetSystemPaletteUse", 1, [](Call&) -> uint32_t { return g_sys.noStatic ? 2 : 1; });
    G("SelectPalette", 3, [](Call& c) -> uint32_t {
        DC* dc = dcGet(c.a(0));
        uint16_t p = (uint16_t)c.a(1);
        if (!dc || !gdiGet(p, GdiType::Palette)) return 0;
        uint16_t old = dc->palette;
        dc->palette = p;
        return old;
    });
    G("RealizePalette", 1, [](Call& c) -> uint32_t {
        DC* dc = dcGet(c.a(0));
        if (!dc) return 0;
        GdiObj* p = gdiGet(dc->palette, GdiType::Palette);
        realize(dc, p);
        return p ? (uint32_t)p->pal.size() : 0;
    });
}

}  // namespace ui

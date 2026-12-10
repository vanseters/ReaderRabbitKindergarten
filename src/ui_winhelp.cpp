// A small WinHelp 3.1 viewer: reads the game's .HLP file and shows its topics, links and pictures.
#include <algorithm>
#include <cstring>
#include <fstream>

#include "emu.h"
#include "ui.h"
#include "vfs.h"

namespace ui {

using dos::upper;

namespace {

struct Run {
    std::string text;
    uint32_t link = 0;  // context hash, 0 = plain text
    bool bold = false;
};
struct Para {
    std::vector<Run> runs;
    int picture = -1;
    bool center = false;
};
struct Topic {
    std::string title;
    std::vector<Para> paras;
};
struct Picture {
    int w = 0, h = 0;
    std::vector<uint8_t> px;  // system palette indices
};

struct HelpFile {
    bool loaded = false;
    std::string title;
    std::vector<Topic> topics;
    std::map<uint32_t, int> hashTopic;
    std::map<int, Picture> pics;  // by |bm number
};

HelpFile g_help;
uint16_t g_viewer = 0;
int g_topic = 0;
std::vector<int> g_history;
int g_scroll = 0;
struct HotRect { Rect r; uint32_t link; };
std::vector<HotRect> g_hot;

uint16_t rd16(const std::vector<uint8_t>& d, size_t o) { return o + 1 < d.size() ? (uint16_t)(d[o] | (d[o + 1] << 8)) : 0; }
uint32_t rd32(const std::vector<uint8_t>& d, size_t o) { return rd16(d, o) | ((uint32_t)rd16(d, o + 2) << 16); }

// compressed integers used throughout the .HLP format
uint32_t scanLong(const std::vector<uint8_t>& b, size_t& q) {
    if (q >= b.size()) return 0;
    if (b[q] & 1) { uint32_t v = rd32(b, q) >> 1; q += 4; return v; }
    uint32_t v = rd16(b, q) >> 1; q += 2; return v;
}
uint32_t scanWord(const std::vector<uint8_t>& b, size_t& q) {
    if (q >= b.size()) return 0;
    if (b[q] & 1) { uint32_t v = rd16(b, q) >> 1; q += 2; return v; }
    uint32_t v = b[q] >> 1; q += 1; return v;
}
int scanInt(const std::vector<uint8_t>& b, size_t& q) {
    if (q >= b.size()) return 0;
    if (b[q] & 1) { int v = (int)(rd16(b, q) >> 1) - 0x4000; q += 2; return v; }
    int v = (int)(b[q] >> 1) - 0x40; q += 1; return v;
}

std::vector<uint8_t> lz77(const uint8_t* s, size_t n) {
    std::vector<uint8_t> out;
    size_t i = 0;
    while (i < n) {
        uint8_t fl = s[i++];
        for (int b = 0; b < 8 && i < n; b++) {
            if (fl & (1 << b)) {
                if (i + 1 >= n) { i = n; break; }
                uint16_t t = (uint16_t)(s[i] | (s[i + 1] << 8));
                i += 2;
                int len = (t >> 12) + 3, dist = (t & 0xfff) + 1;
                for (int k = 0; k < len; k++) out.push_back(dist <= (int)out.size() ? out[out.size() - dist] : 0);
            } else out.push_back(s[i++]);
        }
    }
    return out;
}

std::vector<uint8_t> rle(const uint8_t* s, size_t n, size_t outSize) {
    std::vector<uint8_t> out;
    size_t i = 0;
    while (i < n && out.size() < outSize) {
        uint8_t c = s[i++];
        if (c & 0x80) { size_t k = c & 0x7f; for (size_t j = 0; j < k && i < n; j++) out.push_back(s[i++]); }
        else if (i < n) { out.insert(out.end(), c, s[i]); i++; }
    }
    return out;
}

struct Fs {
    std::vector<uint8_t> d;
    std::map<std::string, size_t> files;
    // B+ tree leaf walker; calls fn(keyStart, recordPtr&) for each entry and lets fn advance the pointer
    template <typename Fn>
    void walk(size_t fileOff, Fn fn) {
        size_t off = fileOff + 9;
        uint16_t pageSize = rd16(d, off + 4);
        int16_t root = (int16_t)rd16(d, off + 26);
        int16_t levels = (int16_t)rd16(d, off + 32);
        size_t pages = off + 38;
        int page = root;
        for (int l = 0; l < levels - 1; l++) page = rd16(d, pages + (size_t)page * pageSize + 6);
        int guard = 0;
        while (page != -1 && page != 0xffff && guard++ < 10000) {
            size_t p = pages + (size_t)page * pageSize;
            int n = (int16_t)rd16(d, p + 2);
            int next = (int16_t)rd16(d, p + 6);
            size_t q = p + 8;
            for (int i = 0; i < n; i++) fn(q);
            page = next;
        }
    }
    bool open(const std::vector<uint8_t>& data) {
        d = data;
        if (d.size() < 16 || rd32(d, 0) != 0x00035f3f) return false;
        walk(rd32(d, 4), [&](size_t& q) {
            std::string name;
            while (q < d.size() && d[q]) name.push_back((char)d[q++]);
            q++;
            files[name] = rd32(d, q);
            q += 4;
        });
        return true;
    }
    std::vector<uint8_t> file(const std::string& n) {
        auto it = files.find(n);
        if (it == files.end()) return {};
        size_t off = it->second;
        uint32_t used = rd32(d, off + 4);
        if (off + 9 + used > d.size()) return {};
        return std::vector<uint8_t>(d.begin() + off + 9, d.begin() + off + 9 + used);
    }
};

void loadPicture(Fs& fs, int n) {
    std::vector<uint8_t> b = fs.file("|bm" + std::to_string(n));
    if (b.size() < 8) return;
    size_t p = rd32(b, 4);
    if (p + 2 > b.size()) return;
    uint8_t type = b[p], pack = b[p + 1];
    size_t q = p + 2;
    std::vector<uint8_t> dib;
    if (type == 8) {  // metafile containing a DIB
        scanWord(b, q);
        q += 4;
        uint32_t dec = scanLong(b, q), comp = scanLong(b, q);
        scanLong(b, q);
        uint32_t coff = rd32(b, q);
        if (p + coff + comp > b.size()) return;
        std::vector<uint8_t> mf = pack == 1 ? rle(&b[p + coff], comp, dec) : std::vector<uint8_t>(b.begin() + p + coff, b.begin() + p + coff + comp);
        size_t r = 18;
        while (r + 6 <= mf.size()) {
            uint32_t sz = rd32(mf, r);
            uint16_t fn = rd16(mf, r + 4);
            if (!sz || !fn) break;
            if (fn == 0x0b41 || fn == 0x0f43) {
                size_t dibOff = r + 6 + (fn == 0x0b41 ? 4 + 16 : 4 + 2 + 16);
                if (dibOff < r + sz * 2) dib.assign(mf.begin() + dibOff, mf.begin() + std::min<size_t>(r + sz * 2, mf.size()));
                break;
            }
            r += sz * 2;
        }
    } else if (type == 6) {  // DIB
        scanLong(b, q); scanLong(b, q);
        scanWord(b, q);
        int bpp = (int)scanWord(b, q);
        int w = (int)scanLong(b, q), h = (int)scanLong(b, q);
        uint32_t used = scanLong(b, q);
        scanLong(b, q);
        uint32_t comp = scanLong(b, q);
        scanLong(b, q);
        uint32_t coff = rd32(b, q);
        q += 8;
        int nc = used ? (int)used : (bpp <= 8 ? (1 << bpp) : 0);
        dib.assign(40, 0);
        dib[0] = 40;
        memcpy(&dib[4], &w, 4);
        memcpy(&dib[8], &h, 4);
        dib[12] = 1;
        dib[14] = (uint8_t)bpp;
        dib.insert(dib.end(), b.begin() + q, b.begin() + std::min(b.size(), q + 4 * nc));
        int stride = ((w * bpp + 31) / 32) * 4;
        std::vector<uint8_t> bits;
        if (p + coff + comp <= b.size()) {
            if (pack == 1) bits = rle(&b[p + coff], comp, (size_t)stride * h);
            else if (pack == 2) bits = lz77(&b[p + coff], comp);
            else if (pack == 3) { auto t = lz77(&b[p + coff], comp); bits = rle(t.data(), t.size(), (size_t)stride * h); }
            else bits.assign(b.begin() + p + coff, b.begin() + p + coff + comp);
        }
        dib.insert(dib.end(), bits.begin(), bits.end());
    }
    if (dib.size() < 40) return;
    int w = (int32_t)rd32(dib, 4), h = (int32_t)rd32(dib, 8);
    int bpp = rd16(dib, 14);
    uint32_t used = rd32(dib, 32);
    int nc = bpp <= 8 ? (used ? (int)used : (1 << bpp)) : 0;
    size_t ct = rd32(dib, 0);
    size_t bitsOff = ct + 4 * nc;
    bool topDown = h < 0;
    h = std::abs(h);
    if (w <= 0 || h <= 0 || w > 2000 || h > 2000) return;
    int stride = ((w * bpp + 31) / 32) * 4;
    Picture pic;
    pic.w = w;
    pic.h = h;
    pic.px.assign((size_t)w * h, C_WHITE);
    std::vector<uint8_t> map(256, 0);
    for (int i = 0; i < nc && ct + 4 * i + 3 <= dib.size(); i++)
        map[i] = nearestSysColor(dib[ct + 4 * i + 2], dib[ct + 4 * i + 1], dib[ct + 4 * i]);
    for (int y = 0; y < h; y++) {
        size_t row = bitsOff + (size_t)(topDown ? y : h - 1 - y) * stride;
        for (int x = 0; x < w; x++) {
            int v = 0;
            if (bpp == 8) { if (row + x < dib.size()) v = dib[row + x]; }
            else if (bpp == 4) { if (row + x / 2 < dib.size()) v = (x & 1) ? (dib[row + x / 2] & 15) : (dib[row + x / 2] >> 4); }
            else if (bpp == 1) { if (row + x / 8 < dib.size()) v = (dib[row + x / 8] >> (7 - (x & 7))) & 1; }
            else if (bpp == 24) {
                size_t o = row + 3 * x;
                if (o + 2 < dib.size()) { pic.px[y * w + x] = nearestSysColor(dib[o + 2], dib[o + 1], dib[o]); continue; }
            }
            pic.px[y * w + x] = map[v];
        }
    }
    g_help.pics[n] = std::move(pic);
}

bool loadHelp(const std::string& hostPath) {
    std::ifstream f(hostPath, std::ios::binary);
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(f)), {});
    Fs fs;
    if (!fs.open(data)) return false;
    HelpFile& H = g_help;
    std::vector<uint8_t> sys = fs.file("|SYSTEM");
    uint16_t flags = rd16(sys, 10);
    for (size_t p = 12; p + 4 <= sys.size();) {
        uint16_t t = rd16(sys, p), n = rd16(sys, p + 2);
        if (t == 1) H.title = std::string((const char*)&sys[p + 4], strnlen((const char*)&sys[p + 4], n));
        p += 4 + n;
    }
    // topic blocks (each keeps its 12-byte header so that TOPICPOS offsets line up)
    std::vector<uint8_t> top = fs.file("|TOPIC");
    size_t bs = flags == 8 ? 2048 : 4096;
    std::vector<std::vector<uint8_t>> blocks;
    for (size_t b = 0; b < top.size(); b += bs) {
        size_t n = std::min(bs, top.size() - b);
        if (n <= 12) break;
        std::vector<uint8_t> blk(top.begin() + b, top.begin() + b + 12);
        if (flags == 4 || flags == 8) { auto d = lz77(&top[b + 12], n - 12); blk.insert(blk.end(), d.begin(), d.end()); }
        else blk.insert(blk.end(), top.begin() + b + 12, top.begin() + b + n);
        blocks.push_back(std::move(blk));
    }
    int posShift = (flags == 4 || flags == 8) ? 14 : 14;
    auto readRecord = [&](uint32_t topicPos, std::vector<uint8_t>& out, size_t want) {
        out.clear();
        size_t blk = topicPos >> posShift, pos = topicPos & ((1u << posShift) - 1);
        while (blk < blocks.size() && out.size() < want) {
            const auto& b = blocks[blk];
            if (pos < b.size()) out.insert(out.end(), b.begin() + pos, b.begin() + std::min(b.size(), pos + (want - out.size())));
            blk++;
            pos = 12;
        }
        return out.size() >= want;
    };
    // topic offsets -> titles (to resolve link hashes)
    std::map<uint32_t, std::string> offTitle;
    if (fs.files.count("|TTLBTREE"))
        fs.walk(fs.files["|TTLBTREE"], [&](size_t& q) {
            uint32_t off = rd32(fs.d, q);
            q += 4;
            std::string t;
            while (q < fs.d.size() && fs.d[q]) t.push_back((char)fs.d[q++]);
            q++;
            offTitle[off] = t;
        });
    std::vector<std::pair<uint32_t, uint32_t>> hashOff;
    if (fs.files.count("|CONTEXT"))
        fs.walk(fs.files["|CONTEXT"], [&](size_t& q) {
            hashOff.push_back({rd32(fs.d, q), rd32(fs.d, q + 4)});
            q += 8;
        });
    uint32_t tpos = blocks.empty() ? 0xffffffffu : rd32(blocks[0], 4);
    int guard = 0;
    std::vector<uint8_t> rec;
    while (tpos != 0xffffffffu && guard++ < 100000) {
        if (!readRecord(tpos, rec, 21)) break;
        int32_t blockSize = (int32_t)rd32(rec, 0);
        uint32_t next = rd32(rec, 12);
        uint32_t dl1 = rd32(rec, 16);
        uint8_t rtype = rec[20];
        if (blockSize <= 21 || dl1 > (uint32_t)blockSize || !readRecord(tpos, rec, (size_t)blockSize)) break;
        std::vector<uint8_t> ld1(rec.begin() + 21, rec.begin() + dl1);
        std::vector<uint8_t> ld2(rec.begin() + dl1, rec.begin() + blockSize);
        if (rtype == 2) {
            Topic t;
            t.title = std::string((const char*)ld2.data(), strnlen((const char*)ld2.data(), ld2.size()));
            H.topics.push_back(t);
        } else if ((rtype == 0x20 || rtype == 0x23) && !H.topics.empty()) {
            Topic& t = H.topics.back();
            size_t q = 0, s2 = 0;
            scanLong(ld1, q);
            scanWord(ld1, q);
            int cols = 0;
            if (rtype == 0x23) {
                cols = ld1[q++];
                uint8_t ttype = ld1[q++];
                if (ttype == 0 || ttype == 2) q += 2;
                q += 4 * cols;
            }
            Para para;
            uint32_t curLink = 0;
            auto nextString = [&]() {
                std::string s;
                while (s2 < ld2.size() && ld2[s2]) s.push_back((char)ld2[s2++]);
                s2++;
                return s;
            };
            auto addText = [&](const std::string& s) {
                if (s.empty()) return;
                Run r;
                r.text = s;
                r.link = curLink;
                para.runs.push_back(r);
            };
            bool done = false;
            int cells = 0;
            while (!done && q < ld1.size()) {
                if (rtype == 0x23) {
                    int16_t col = (int16_t)rd16(ld1, q);
                    q += 2;
                    if (col == -1) break;
                    q += 3;
                    cells++;
                }
                q += 2;  // unknown bytes
                q += 2;  // id
                uint16_t bits = rd16(ld1, q);
                q += 2;
                if (bits & 0x0001) scanLong(ld1, q);
                if (bits & 0x0002) scanInt(ld1, q);
                if (bits & 0x0004) scanInt(ld1, q);
                if (bits & 0x0008) scanInt(ld1, q);
                if (bits & 0x0010) scanInt(ld1, q);
                if (bits & 0x0020) scanInt(ld1, q);
                if (bits & 0x0040) scanInt(ld1, q);
                if (bits & 0x0100) q += 3;
                if (bits & 0x0200) {
                    int nt = scanInt(ld1, q);
                    for (int i = 0; i < nt; i++) { uint32_t tab = scanWord(ld1, q); if (tab & 0x4000) scanWord(ld1, q); }
                }
                para.center = bits & 0x0800;
                // formatting commands interleaved with strings
                for (;;) {
                    addText(nextString());
                    if (q >= ld1.size()) { done = true; break; }
                    uint8_t c = ld1[q++];
                    if (c == 0xff) { if (rtype == 0x20) done = true; break; }
                    switch (c) {
                        case 0x20: q += 4; break;
                        case 0x21: q += 2; break;
                        case 0x80: q += 2; break;
                        case 0x81: addText("\n"); break;
                        case 0x82:
                            if (!para.runs.empty() || para.picture >= 0) t.paras.push_back(para);
                            para = Para();
                            break;
                        case 0x83: addText("    "); break;
                        case 0x86: case 0x87: case 0x88: {
                            uint8_t pt = ld1[q++];
                            uint32_t sz = scanLong(ld1, q);
                            if (pt == 0x22) scanWord(ld1, q);
                            size_t data = q;
                            if (pt == 0x03 || pt == 0x22) {
                                int picNo = rd16(ld1, data + 2);
                                if (!para.runs.empty()) { t.paras.push_back(para); para = Para(); }
                                Para pp;
                                pp.picture = picNo;
                                pp.center = true;
                                t.paras.push_back(pp);
                                if (!H.pics.count(picNo)) loadPicture(fs, picNo);
                            }
                            q = data + sz;
                            break;
                        }
                        case 0x89: curLink = 0; break;
                        case 0x8b: addText(" "); break;
                        case 0x8c: addText("-"); break;
                        case 0xc8: case 0xcc: { uint16_t n = rd16(ld1, q); q += 2 + n; break; }
                        case 0xe0: case 0xe1: q += 4; curLink = 0; break;
                        case 0xe2: case 0xe3: case 0xe6: case 0xe7: curLink = rd32(ld1, q); q += 4; break;
                        case 0xea: case 0xeb: case 0xee: case 0xef: { uint16_t n = rd16(ld1, q); q += 2 + n; break; }
                        default: break;
                    }
                }
            }
            if (!para.runs.empty()) t.paras.push_back(para);
            (void)cells;
        }
        if (next == tpos) break;
        tpos = next;
    }
    // hash -> topic index through the title table
    for (auto& ho : hashOff) {
        auto it = offTitle.upper_bound(ho.second);
        if (it == offTitle.begin()) continue;
        --it;
        for (size_t i = 0; i < H.topics.size(); i++)
            if (H.topics[i].title == it->second) { H.hashTopic[ho.first] = (int)i; break; }
    }
    H.loaded = !H.topics.empty();
    return H.loaded;
}

// ---------------------------------------------------------------------------
// viewer window
const int kTop = 28;  // button bar height

FontInst* helpFont(bool bold, bool big) {
    static std::shared_ptr<FontInst> f[4];
    int i = (bold ? 1 : 0) + (big ? 2 : 0);
    if (!f[i]) {
        uint8_t lf[50] = {};
        int h = big ? -16 : -13;
        lf[0] = (uint8_t)h; lf[1] = 0xff;
        int wt = bold ? 700 : 400;
        lf[8] = (uint8_t)wt; lf[9] = (uint8_t)(wt >> 8);
        strcpy((char*)&lf[18], "Arial");
        f[i] = fontCreate(lf);
    }
    return f[i].get();
}

int layout(Wnd* w, bool draw, const Region& clip) {
    g_hot.clear();
    if (g_topic < 0 || g_topic >= (int)g_help.topics.size()) return 0;
    Topic& t = g_help.topics[g_topic];
    Rect area(w->cr.l + 10, w->cr.t + kTop + 6, w->cr.r - 10, w->cr.b - 6);
    int y = area.t - g_scroll;
    Rect view(w->cr.l, w->cr.t + kTop, w->cr.r, w->cr.b);
    Rect cl = clip.bounds().inter(view);
    for (size_t pi = 0; pi < t.paras.size(); pi++) {
        Para& p = t.paras[pi];
        bool title = pi == 0;
        if (p.picture >= 0) {
            auto it = g_help.pics.find(p.picture);
            if (it == g_help.pics.end()) continue;
            Picture& pic = it->second;
            int scale = 1;
            int pw = pic.w, ph = pic.h;
            while (pw / scale > area.w()) scale++;
            pw /= scale; ph /= scale;
            int x0 = area.l + (area.w() - pw) / 2;
            if (draw) {
                for (int yy = 0; yy < ph; yy++) {
                    int sy = y + yy;
                    if (sy < cl.t || sy >= cl.b) continue;
                    for (int xx = 0; xx < pw; xx++) {
                        int sx = x0 + xx;
                        if (sx < cl.l || sx >= cl.r) continue;
                        g_sys.screen[sy * Sys::W + sx] = indexToScreenPixel(pic.px[(yy * scale) * pic.w + xx * scale]);
                    }
                }
            }
            y += ph + 8;
            continue;
        }
        FontInst* f = helpFont(title, title);
        // word wrap
        int x = area.l;
        int lh = f->height + 1;
        for (auto& r : p.runs) {
            std::string text = r.text;
            size_t i = 0;
            while (i <= text.size()) {
                if (i < text.size() && text[i] == '\n') { x = area.l; y += lh; i++; continue; }
                size_t j = i;
                while (j < text.size() && text[j] != ' ' && text[j] != '\n') j++;
                std::string word = text.substr(i, j - i);
                bool space = j < text.size() && text[j] == ' ';
                int ww = f->textWidth(word);
                if (x + ww > area.r && x > area.l) { x = area.l; y += lh; }
                if (draw && !word.empty() && y + lh > cl.t && y < cl.b) {
                    uint8_t col = r.link ? C_DKGREEN : C_BLACK;
                    drawTextScreen(x, y, word, col, f, cl);
                    if (r.link) fillRectScreen(Rect(x, y + f->ascent + 1, x + ww, y + f->ascent + 2).inter(cl), col);
                }
                if (r.link && !word.empty()) g_hot.push_back({Rect(x, y, x + ww, y + lh), r.link});
                x += ww;
                if (space) {
                    int sw = f->textWidth(" ");
                    if (r.link && draw && y + lh > cl.t && y < cl.b && j + 1 < text.size())
                        fillRectScreen(Rect(x, y + f->ascent + 1, x + sw, y + f->ascent + 2).inter(cl), C_DKGREEN);
                    x += sw;
                }
                if (j >= text.size()) break;
                i = j + 1;
            }
        }
        y += lh + (title ? 8 : 6);
    }
    return y + g_scroll - area.t;
}

void updateScrollRange(Wnd* w) {
    int total = layout(w, false, Region());
    int view = w->cr.h() - kTop - 12;
    w->vscroll.min = 0;
    w->vscroll.max = std::max(0, total - view);
    g_scroll = std::max(0, std::min(g_scroll, w->vscroll.max));
    w->vscroll.pos = g_scroll;
    w->ncDirty = true;
}

void goTopic(Wnd* w, int t, bool push) {
    if (t < 0 || t >= (int)g_help.topics.size()) return;
    if (push && t != g_topic) g_history.push_back(g_topic);
    g_topic = t;
    g_scroll = 0;
    updateScrollRange(w);
    invalidate(w, nullptr, true);
}

uint32_t viewerProc(Wnd* w, uint32_t msg, uint32_t wp, uint32_t lp) {
    switch (msg) {
        case WM_CREATE: {
            createWindow(0, "BUTTON", "&Contents", WS_CHILD | WS_VISIBLE, 4, 3, 80, 22, w->h, 1, 0, 0);
            createWindow(0, "BUTTON", "&Back", WS_CHILD | WS_VISIBLE, 88, 3, 80, 22, w->h, 2, 0, 0);
            createWindow(0, "BUTTON", "C&lose", WS_CHILD | WS_VISIBLE, 172, 3, 80, 22, w->h, 3, 0, 0);
            for (uint16_t c : w->children) sendMessage(c, WM_SETFONT, stockObject(12), 0);
            return 0;
        }
        case WM_PAINT: {
            Region vis = visibleRegion(w, true);
            Region clip = w->invalid.empty() ? vis : w->invalid.offset(w->cr.l, w->cr.t).intersect(vis);
            w->invalid = Region();
            w->erase = false;
            // only draw where visible: draw into the screen within visible rects
            for (auto& r : clip.rects) {
                Rect bar(w->cr.l, w->cr.t, w->cr.r, w->cr.t + kTop);
                fillRectScreen(r.inter(bar), C_LTGRAY);
                fillRectScreen(r.inter(Rect(w->cr.l, w->cr.t + kTop - 1, w->cr.r, w->cr.t + kTop)), C_BLACK);
                fillRectScreen(r.inter(Rect(w->cr.l, w->cr.t + kTop, w->cr.r, w->cr.b)), C_WHITE);
                Region one(r);
                layout(w, true, one);
            }
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        case WM_SIZE: updateScrollRange(w); return 0;
        case WM_COMMAND:
            wp &= 0xffff;
            if (wp == 1) goTopic(w, 0, true);
            else if (wp == 2) {
                if (!g_history.empty()) { int t = g_history.back(); g_history.pop_back(); goTopic(w, t, false); }
            } else if (wp == 3) destroyWindow(w->h);
            return 0;
        case WM_LBUTTONDOWN: {
            int x = (int16_t)lp + w->cr.l, y = (int16_t)(lp >> 16) + w->cr.t;

            for (auto& h : g_hot) {
                if (h.r.contains(x, y)) {
                    auto it = g_help.hashTopic.find(h.link);
                    if (it != g_help.hashTopic.end()) goTopic(w, it->second, true);
                    return 0;
                }
            }
            return 0;
        }
        case WM_SETCURSOR: {
            int x = g_sys.mouseX, y = g_sys.mouseY;
            for (auto& h : g_hot)
                if (h.r.contains(x, y)) { g_sys.cursor = 0; return 1; }
            g_sys.cursor = 0;
            return 1;
        }
        case WM_KEYDOWN: {
            int old = g_scroll;
            if (wp == 0x28) g_scroll += 16;
            else if (wp == 0x26) g_scroll -= 16;
            else if (wp == 0x22) g_scroll += w->cr.h() - kTop - 30;
            else if (wp == 0x21) g_scroll -= w->cr.h() - kTop - 30;
            else if (wp == 0x1b) { destroyWindow(w->h); return 0; }
            else if (wp == 0x08) { viewerProc(w, WM_COMMAND, 2, 0); return 0; }
            g_scroll = std::max(0, std::min(g_scroll, w->vscroll.max));
            if (g_scroll != old) { w->vscroll.pos = g_scroll; w->ncDirty = true; invalidate(w, nullptr, true); }
            return 0;
        }
        case WM_VSCROLL: {
            int page = w->cr.h() - kTop - 30;
            switch (wp & 0xffff) {
                case 0: g_scroll -= 16; break;
                case 1: g_scroll += 16; break;
                case 2: g_scroll -= page; break;
                case 3: g_scroll += page; break;
                case 4: case 5: g_scroll = (int16_t)(wp >> 16); break;
                default: return 0;
            }
            g_scroll = std::max(0, std::min(g_scroll, w->vscroll.max));
            w->vscroll.pos = g_scroll;
            w->ncDirty = true;
            invalidate(w, nullptr, true);
            return 0;
        }
        case WM_DESTROY: g_viewer = 0; return 0;
    }
    return defWindowProc(w, msg, wp, lp);
}

}  // namespace

void winHelp(const std::string& file, uint32_t cmd, uint32_t data) {
    emu::log("WinHelp(%s, %u, %u)", file.c_str(), cmd, data);
    if (cmd == 2) {  // HELP_QUIT
        if (wndGet(g_viewer)) destroyWindow(g_viewer);
        return;
    }
    if (!g_help.loaded) {
        std::string f = file.find('\\') == std::string::npos && file.find(':') == std::string::npos ? dos::g_vfs.cwd() + "\\" + file : file;
        std::string host = dos::g_vfs.toHost(f);
        if (host.empty() || !loadHelp(host)) {
            messageBox(g_sys.active, "The help file " + upper(file) + " could not be opened.", "Help", 0x30);
            return;
        }
    }
    static bool reg = false;
    if (!reg) {
        reg = true;
        auto c = std::make_unique<WndClass>();
        c->name = "MS_WINHELP";
        c->wndProc = makeNativeWndProc(viewerProc);
        g_sys.classes["MS_WINHELP"] = std::move(c);
    }
    Wnd* v = wndGet(g_viewer);
    if (!v) {
        int W = 520, H = 400;
        g_viewer = createWindow(0, "MS_WINHELP", g_help.title.empty() ? "Help" : g_help.title,
                                0x80000000u | WS_CAPTION | WS_SYSMENU | WS_VSCROLL | WS_VISIBLE, (Sys::W - W) / 2,
                                (Sys::H - H) / 2, W, H, 0, 0, 0, 0);
        v = wndGet(g_viewer);
        g_history.clear();
    }
    if (!v) return;
    bringToTop(v);
    goTopic(v, 0, false);
}

}  // namespace ui

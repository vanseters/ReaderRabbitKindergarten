// Built-in window classes: BUTTON, STATIC, EDIT, LISTBOX, dialog (#32770).
#include <algorithm>
#include <cstring>

#include "ui.h"

namespace ui {

void drawScrollBar(const Rect& r, bool vert, const ScrollInfo& si, bool enabled);
void drawEdgeScreen(const Rect& r, bool raised, bool outerOnly);

enum CtlKind { K_BUTTON, K_STATIC, K_EDIT, K_LISTBOX, K_DIALOG, K_SCROLLBAR, K_OTHER };

struct Control {
    CtlKind kind = K_OTHER;
    // button
    int check = 0;
    bool pressed = false, tracking = false, focused = false;
    // edit
    std::string text;
    int selStart = 0, selEnd = 0;
    int firstLine = 0, xoff = 0;
    bool modified = false, dragging = false;
    int limit = 30000;
    std::vector<std::pair<int, int>> lines;  // start, length
    // listbox
    std::vector<std::string> items;
    std::vector<uint32_t> itemData;
    int cur = -1, top = 0;
    // scroll bar
    ScrollInfo sb;
    // dialog
    std::function<uint32_t(Wnd*, uint32_t, uint32_t, uint32_t)> nativeDlg;
};

void ControlDeleter::operator()(Control* c) const { delete c; }

static uint32_t notify(Wnd* w, uint32_t code) {
    if (!(w->style & WS_CHILD)) return 0;
    return sendMessage(w->parent, WM_COMMAND, MAKELONG(w->id, code), w->h);
}

// Gets a DC for painting a control (BeginPaint semantics) and asks the parent for colours.
struct CtlPaint {
    uint16_t hdc = 0;
    DC* dc = nullptr;
    uint32_t brush = 0;
    // ctlType: WM_CTLCOLORxxx message
    CtlPaint(Wnd* w, uint32_t ctlType, bool paint) {
        hdc = dcCreateForWindow(w->h, true, paint);
        dc = dcGet(hdc);
        if (paint) {
            dc->hasPaintRgn = true;
            dc->paintRgn = (w->invalid.empty() ? Region(Rect(0, 0, w->cr.w(), w->cr.h())) : w->invalid).offset(w->cr.l, w->cr.t);
            w->invalid = Region();
            w->erase = false;
        }
        if (w->font) dc->font = w->font;
        else dc->font = stockObject(17);
        bool white = ctlType == WM_CTLCOLOREDIT || ctlType == WM_CTLCOLORLISTBOX;
        dc->textColor = 0;
        dc->bkColor = white ? 0xffffff : 0xc0c0c0;
        Wnd* p = wndGet(w->parent);
        if (p && (w->style & WS_CHILD)) brush = sendMessage(p->h, ctlType, hdc, w->h);
        dc = dcGet(hdc);
        if (!brush || (brush > 25 && !gdiGetAny((uint16_t)brush))) brush = white ? 6 : 16;
    }
    ~CtlPaint() { dcRelease(hdc); }
};

// ---------------------------------------------------------------------------
// drawing primitives in client coordinates via a DC
static void fillC(DC* dc, const Rect& r, uint32_t color) {
    static uint16_t h = 0;
    if (!h) {
        auto o = std::make_unique<GdiObj>();
        o->type = GdiType::Brush;
        o->stock = true;
        h = gdiAdd(std::move(o));
    }
    gdiGet(h, GdiType::Brush)->color = color;
    fillRectDC(dc, r, h);
}
// Windows 95 3-D edges in client coordinates
static void edgeC(DC* dc, const Rect& r, bool raised, bool outerOnly = false) {
    uint32_t tlo = raised ? 0xc0c0c0 : 0x808080, bro = raised ? 0x000000 : 0xffffff;
    uint32_t tli = raised ? 0xffffff : 0x000000, bri = raised ? 0x808080 : 0xc0c0c0;
    fillC(dc, Rect(r.l, r.t, r.r - 1, r.t + 1), tlo);
    fillC(dc, Rect(r.l, r.t, r.l + 1, r.b - 1), tlo);
    fillC(dc, Rect(r.l, r.b - 1, r.r, r.b), bro);
    fillC(dc, Rect(r.r - 1, r.t, r.r, r.b), bro);
    if (outerOnly) return;
    Rect i = r.inflate(-1);
    fillC(dc, Rect(i.l, i.t, i.r - 1, i.t + 1), tli);
    fillC(dc, Rect(i.l, i.t, i.l + 1, i.b - 1), tli);
    fillC(dc, Rect(i.l, i.b - 1, i.r, i.b), bri);
    fillC(dc, Rect(i.r - 1, i.t, i.r, i.b), bri);
}
static void frameC(DC* dc, const Rect& r, uint32_t c) {
    fillC(dc, Rect(r.l, r.t, r.r, r.t + 1), c);
    fillC(dc, Rect(r.l, r.b - 1, r.r, r.b), c);
    fillC(dc, Rect(r.l, r.t, r.l + 1, r.b), c);
    fillC(dc, Rect(r.r - 1, r.t, r.r, r.b), c);
}
static void focusRect(DC* dc, const Rect& r) {
    for (int x = r.l; x < r.r; x += 2) { invertRectDC(dc, Rect(x, r.t, x + 1, r.t + 1)); invertRectDC(dc, Rect(x, r.b - 1, x + 1, r.b)); }
    for (int y = r.t + 2; y < r.b - 1; y += 2) { invertRectDC(dc, Rect(r.l, y, r.l + 1, y + 1)); invertRectDC(dc, Rect(r.r - 1, y, r.r, y + 1)); }
}

// ---------------------------------------------------------------------------
// BUTTON
static void ownerDrawButton(Wnd* w, uint16_t hdc, uint32_t action) {
    Control& c = *w->ctl;
    size_t mark = g.scratchMark();
    uint32_t dis = g.scratchAlloc(48);
    g.wd(dis, 4);  // ODT_BUTTON
    g.wd(dis + 4, w->id);
    g.wd(dis + 8, 0);
    g.wd(dis + 12, action);
    uint32_t state = (c.pressed ? 1 : 0) | (c.focused ? 0x10 : 0) | (isEnabledDeep(w) ? 0 : 4);
    g.wd(dis + 16, state);
    g.wd(dis + 20, w->h);
    g.wd(dis + 24, hdc);
    writeRect(dis + 28, Rect(0, 0, w->cr.w(), w->cr.h()));
    g.wd(dis + 44, 0);
    sendMessage(w->parent, WM_DRAWITEM, w->id, dis);
    g.scratchRelease(mark);
}

static void paintButton(Wnd* w) {
    Control& c = *w->ctl;
    int type = w->style & 0x0f;
    CtlPaint cp(w, type == 7 ? WM_CTLCOLORSTATIC : WM_CTLCOLORBTN, true);
    DC* dc = cp.dc;
    Rect r(0, 0, w->cr.w(), w->cr.h());
    if (type == 0xb) { ownerDrawButton(w, cp.hdc, 1); return; }  // BS_OWNERDRAW
    FontInst* f = dcFont(dc);
    bool disabled = !isEnabledDeep(w);
    dc->bkMode = 1;
    if (type == 0 || type == 1) {  // push buttons (Windows 95)
        bool def = type == 1 || (c.focused && w->isDialog == false && type == 0 && false);
        Rect b = r;
        fillC(dc, b, 0xc0c0c0);
        if (def) { fillC(dc, Rect(b.l, b.t, b.r, b.t + 1), 0); fillC(dc, Rect(b.l, b.b - 1, b.r, b.b), 0);
                   fillC(dc, Rect(b.l, b.t, b.l + 1, b.b), 0); fillC(dc, Rect(b.r - 1, b.t, b.r, b.b), 0); b = b.inflate(-1); }
        if (c.pressed) {
            fillC(dc, Rect(b.l, b.t, b.r, b.t + 1), 0x808080);
            fillC(dc, Rect(b.l, b.b - 1, b.r, b.b), 0x808080);
            fillC(dc, Rect(b.l, b.t, b.l + 1, b.b), 0x808080);
            fillC(dc, Rect(b.r - 1, b.t, b.r, b.b), 0x808080);
        } else {
            fillC(dc, Rect(b.l, b.t, b.r - 1, b.t + 1), 0xffffff);
            fillC(dc, Rect(b.l, b.t, b.l + 1, b.b - 1), 0xffffff);
            fillC(dc, Rect(b.l, b.b - 1, b.r, b.b), 0x000000);
            fillC(dc, Rect(b.r - 1, b.t, b.r, b.b), 0x000000);
            fillC(dc, Rect(b.l + 1, b.b - 2, b.r - 1, b.b - 1), 0x808080);
            fillC(dc, Rect(b.r - 2, b.t + 1, b.r - 1, b.b - 1), 0x808080);
        }
        Rect tr = b;
        if (c.pressed) tr = tr.offset(1, 1);
        if (disabled) {
            dc->textColor = 0xffffff;
            drawTextDC(dc, w->text, tr.offset(1, 1), 0x25);
            dc->textColor = 0x808080;
        } else dc->textColor = 0;
        drawTextDC(dc, w->text, tr, 0x25);
        if (c.focused) focusRect(dc, b.inflate(-3));
        return;
    }
    if (type == 7) {  // group box: etched frame and caption only
        int th = f->height;
        Rect fr(0, th / 2, r.r, r.b);
        fillC(dc, Rect(fr.l, fr.t, fr.r - 1, fr.t + 1), 0x808080);
        fillC(dc, Rect(fr.l, fr.t, fr.l + 1, fr.b - 1), 0x808080);
        fillC(dc, Rect(fr.l + 1, fr.t + 1, fr.r - 2, fr.t + 2), 0xffffff);
        fillC(dc, Rect(fr.l + 1, fr.t + 1, fr.l + 2, fr.b - 2), 0xffffff);
        fillC(dc, Rect(fr.l, fr.b - 2, fr.r - 1, fr.b - 1), 0x808080);
        fillC(dc, Rect(fr.r - 2, fr.t, fr.r - 1, fr.b - 1), 0x808080);
        fillC(dc, Rect(fr.l, fr.b - 1, fr.r, fr.b), 0xffffff);
        fillC(dc, Rect(fr.r - 1, fr.t, fr.r, fr.b), 0xffffff);
        if (!w->text.empty()) {
            int tw = f->textWidth(w->text);
            fillRectDC(dc, Rect(6, 0, 6 + tw + 4, th), cp.brush);
            dc->textColor = disabled ? 0x808080 : 0;
            drawTextDC(dc, w->text, Rect(8, 0, 8 + tw + 2, th), 0x20);
        }
        return;
    }
    fillRectDC(dc, r, cp.brush);
    int box = 13;
    int by = (r.h() - box) / 2;
    bool radio = type == 4 || type == 9;
    bool leftText = (w->style & 0x20) != 0;  // BS_LEFTTEXT
    int bx = leftText ? r.r - box : 0;
    if (radio) {
        // Windows 95 radio button: sunken circle, white inside
        static const char* circ[12] = {"    DDDD    ", "  DDKKKKDD  ", " DKKWWWWKKH ", " DKWWWWWWLH ",
                                       "DKWWWWWWWWLH", "DKWWWWWWWWLH", "DKWWWWWWWWLH", "DKWWWWWWWWLH",
                                       " DKWWWWWWLH ", " DLLWWWWLLH ", "  HHLLLLHH  ", "    HHHH    "};
        for (int y = 0; y < 12; y++)
            for (int x = 0; x < 12; x++) {
                char ch = circ[y][x];
                uint32_t col = ch == 'D' ? 0x808080 : ch == 'K' ? 0 : ch == 'W' ? (c.pressed || disabled ? 0xc0c0c0 : 0xffffff)
                             : ch == 'L' ? 0xc0c0c0 : ch == 'H' ? 0xffffff : 0xffffffffu;
                if (col != 0xffffffffu) fillC(dc, Rect(bx + x, by + y, bx + x + 1, by + y + 1), col);
            }
        if (c.check) { fillC(dc, Rect(bx + 4, by + 5, bx + 8, by + 7), 0); fillC(dc, Rect(bx + 5, by + 4, bx + 7, by + 8), 0); }
    } else {
        Rect bxr(bx, by, bx + box, by + box);
        edgeC(dc, bxr, false);
        fillC(dc, bxr.inflate(-2), c.pressed || disabled ? 0xc0c0c0 : 0xffffff);
        if (c.check == 1 || c.check == 2) {
            uint32_t col = c.check == 2 || disabled ? 0x808080 : 0;
            int cx = bx + 3, cy = by + 5;
            for (int k = 0; k < 3; k++) fillC(dc, Rect(cx + k, cy + k, cx + k + 1, cy + k + 3), col);
            for (int k = 0; k < 4; k++) fillC(dc, Rect(cx + 3 + k, cy + 1 - k, cx + 4 + k, cy + 4 - k), col);
        }
    }
    Rect tr = leftText ? Rect(0, 0, r.r - box - 4, r.h()) : Rect(box + 4, 0, r.r, r.h());
    if (disabled) {
        dc->textColor = 0xffffff;
        drawTextDC(dc, w->text, tr.offset(1, 1), leftText ? 0x26 : 0x24);
        dc->textColor = 0x808080;
    } else dc->textColor = 0;
    drawTextDC(dc, w->text, tr, leftText ? 0x26 : 0x24);
    if (c.focused) {
        int tw = f->textWidth(w->text);
        int tx = leftText ? tr.r - tw : tr.l;
        focusRect(dc, Rect(tx - 1, (r.h() - f->height) / 2 - 1, tx + tw + 1, (r.h() + f->height) / 2 + 1));
    }
}

static void clickButton(Wnd* w) {
    Control& c = *w->ctl;
    int type = w->style & 0x0f;
    if (type == 3) c.check = !c.check;                       // BS_AUTOCHECKBOX
    else if (type == 6) c.check = (c.check + 1) % 3;         // BS_AUTO3STATE
    else if (type == 9) {                                    // BS_AUTORADIOBUTTON
        Wnd* p = wndGet(w->parent);
        if (p)
            for (uint16_t h : p->children) {
                Wnd* o = wndGet(h);
                if (o && o != w && o->ctl && o->ctl->kind == K_BUTTON && (o->style & 0x0f) == 9 && o->ctl->check) {
                    o->ctl->check = 0;
                    invalidate(o, nullptr, false);
                }
            }
        c.check = 1;
    }
    invalidate(w, nullptr, false);
    notify(w, 0);  // BN_CLICKED
}

static uint32_t buttonProc(Wnd* w, uint32_t msg, uint32_t wp, uint32_t lp) {
    Control& c = *w->ctl;
    int type = w->style & 0x0f;
    switch (msg) {
        case WM_PAINT: paintButton(w); return 0;
        case WM_ERASEBKGND: return 1;
        case WM_GETDLGCODE:
            if (type == 1) return 0x10;               // DLGC_DEFPUSHBUTTON
            if (type == 0) return 0x20;               // DLGC_UNDEFPUSHBUTTON
            if (type == 4 || type == 9) return 0x40;  // DLGC_RADIOBUTTON
            if (type == 7) return 0x100;              // DLGC_STATIC
            return 0;
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK:
            if (type == 7) return 0;
            c.tracking = true;
            c.pressed = true;
            g_sys.capture = w->h;
            setFocus(w->h);
            invalidate(w, nullptr, false);
            return 0;
        case WM_MOUSEMOVE:
            if (c.tracking) {
                int x = (int16_t)lp, y = (int16_t)(lp >> 16);
                bool in = Rect(0, 0, w->cr.w(), w->cr.h()).contains(x, y);
                if (in != c.pressed) { c.pressed = in; invalidate(w, nullptr, false); }
            }
            return 0;
        case WM_LBUTTONUP: {
            if (!c.tracking) return 0;
            c.tracking = false;
            if (g_sys.capture == w->h) g_sys.capture = 0;
            bool click = c.pressed;
            c.pressed = false;
            invalidate(w, nullptr, false);
            if (click) clickButton(w);
            return 0;
        }
        case WM_KEYDOWN:
            if (wp == ' ' && !c.pressed) { c.pressed = true; invalidate(w, nullptr, false); }
            return 0;
        case WM_KEYUP:
            if (wp == ' ' && c.pressed) {
                c.pressed = false;
                clickButton(w);
            }
            return 0;
        case WM_SETFOCUS: c.focused = true; invalidate(w, nullptr, false); return 0;
        case WM_KILLFOCUS: c.focused = false; c.pressed = false; invalidate(w, nullptr, false); return 0;
        case WM_ENABLE: invalidate(w, nullptr, true); return 0;
        case WM_SETTEXT: defWindowProc(w, msg, wp, lp); invalidate(w, nullptr, true); return 1;
        case WM_SETFONT: w->font = (uint16_t)wp; if (lp) invalidate(w, nullptr, true); return 0;
        case 0xf0: return (uint32_t)c.check;                                                         // BM_GETCHECK
        case 0xf1: if (c.check != (int)wp) { c.check = (int)wp; invalidate(w, nullptr, false); } return 0;  // BM_SETCHECK
        case 0xf2: return (uint32_t)(c.check | (c.pressed ? 4 : 0) | (c.focused ? 8 : 0));            // BM_GETSTATE
        case 0xf3: c.pressed = wp != 0; invalidate(w, nullptr, false); return 0;                      // BM_SETSTATE
        case 0xf4: w->style = (w->style & ~0xffffu) | (wp & 0xffff); invalidate(w, nullptr, true); return 0;  // BM_SETSTYLE
        case 0xf5: clickButton(w); return 0;                                                          // BM_CLICK
    }
    return defWindowProc(w, msg, wp, lp);
}

// ---------------------------------------------------------------------------
// STATIC
static uint32_t staticProc(Wnd* w, uint32_t msg, uint32_t wp, uint32_t lp) {
    switch (msg) {
        case WM_PAINT: {
            CtlPaint cp(w, WM_CTLCOLORSTATIC, true);
            DC* dc = cp.dc;
            Rect r(0, 0, w->cr.w(), w->cr.h());
            int type = w->style & 0x1f;
            if (type == 3 || type == 0xe) { fillRectDC(dc, r, cp.brush); return 0; }  // SS_ICON / SS_BITMAP: not drawn
            if (type >= 0x10 && type <= 0x12) {  // SS_ETCHEDHORZ / VERT / FRAME
                fillRectDC(dc, r, cp.brush);
                if (type == 0x10) { fillC(dc, Rect(0, 0, r.r, 1), 0x808080); fillC(dc, Rect(0, 1, r.r, 2), 0xffffff); }
                else if (type == 0x11) { fillC(dc, Rect(0, 0, 1, r.b), 0x808080); fillC(dc, Rect(1, 0, 2, r.b), 0xffffff); }
                else { edgeC(dc, r, false, true); edgeC(dc, r.inflate(-1), true, true); }
                return 0;
            }
            if (type >= 4 && type <= 9) {
                static const uint32_t cols[3] = {0x000000, 0x808080, 0xffffff};
                if (type <= 6) fillC(dc, r, cols[type - 4]);
                else { fillRectDC(dc, r, cp.brush); frameC(dc, r, cols[type - 7]); }
                return 0;
            }
            fillRectDC(dc, r, cp.brush);
            dc->bkMode = 1;
            uint32_t fmt = 0x10;
            if (type == 1) fmt = 0x11;
            else if (type == 2) fmt = 0x12;
            else if (type == 0xb) fmt = 0x20;  // SS_SIMPLE
            else if (type == 0xc) fmt = 0x20;  // SS_LEFTNOWORDWRAP
            if (w->style & 0x80) fmt |= 0x800;
            if (w->style & 0x200) fmt = (fmt & ~0x10u) | 0x24;  // SS_CENTERIMAGE: single line, centred vertically
            if (!isEnabledDeep(w)) {
                dc->textColor = 0xffffff;
                drawTextDC(dc, w->text, r.offset(1, 1), fmt);
                dc->textColor = 0x808080;
            }
            drawTextDC(dc, w->text, r, fmt);
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        case WM_SETTEXT: defWindowProc(w, msg, wp, lp); invalidate(w, nullptr, true); return 1;
        case WM_SETFONT: w->font = (uint16_t)wp; if (lp) invalidate(w, nullptr, true); return 0;
        case WM_NCHITTEST: return (w->style & 0x100) ? 1 : (uint32_t)-1;  // SS_NOTIFY
        case WM_LBUTTONDOWN: if (w->style & 0x100) notify(w, 0); return 0;  // STN_CLICKED
        case WM_GETDLGCODE: return 0x100;
    }
    return defWindowProc(w, msg, wp, lp);
}

// ---------------------------------------------------------------------------
// EDIT
static bool isMulti(Wnd* w) { return w->style & 4; }

static FontInst* ctlFont(Wnd* w) {
    GdiObj* f = gdiGet(w->font, GdiType::Font);
    if (!f) f = gdiGet(stockObject(17), GdiType::Font);
    if (!f->font) f->font = fontCreate(f->logfont.data());
    return f->font.get();
}

static Rect editRect(Wnd* w) {
    Rect r(0, 0, w->cr.w(), w->cr.h());
    if (isMulti(w)) return Rect(r.l + 1, r.t, r.r - 1, r.b);
    return Rect(r.l + 2, r.t + 1, r.r - 2, r.b - 1);
}

static std::string displayText(Wnd* w, const std::string& s) {
    if (w->style & 0x20) return std::string(s.size(), '*');
    return s;
}

static void wrapLines(Wnd* w) {
    Control& c = *w->ctl;
    c.lines.clear();
    FontInst* f = ctlFont(w);
    const std::string& t = c.text;
    if (!isMulti(w)) { c.lines.push_back({0, (int)t.size()}); return; }
    int width = editRect(w).w();
    bool wrap = !(w->style & 0x80);  // ES_AUTOHSCROLL disables wrapping
    int i = 0, n = (int)t.size();
    while (true) {
        int lineStart = i;
        int lineEnd = i;
        while (lineEnd < n && t[lineEnd] != '\r' && t[lineEnd] != '\n') lineEnd++;
        // wrap [lineStart, lineEnd)
        int s = lineStart;
        while (true) {
            if (!wrap || f->textWidth(t.substr(s, lineEnd - s)) <= width) {
                c.lines.push_back({s, lineEnd - s});
                break;
            }
            int brk = -1, w2 = 0;
            for (int k = s; k < lineEnd; k++) {
                w2 += f->glyph((uint8_t)t[k]).adv;
                if (w2 > width) break;
                if (t[k] == ' ') brk = k;
            }
            if (brk < 0) {
                // hard break inside word
                int k = s, ww = 0;
                while (k < lineEnd) { ww += f->glyph((uint8_t)t[k]).adv; if (ww > width && k > s) break; k++; }
                c.lines.push_back({s, k - s});
                s = k;
            } else {
                c.lines.push_back({s, brk + 1 - s});
                s = brk + 1;
            }
            if (s >= lineEnd) { break; }
        }
        if (lineEnd >= n) break;
        i = lineEnd;
        if (t[i] == '\r') i++;
        if (i < n && t[i] == '\n') i++;
        if (i >= n) { c.lines.push_back({n, 0}); break; }
    }
    if (c.lines.empty()) c.lines.push_back({0, 0});
}

static int lineOf(Control& c, int pos) {
    for (int i = (int)c.lines.size() - 1; i >= 0; i--)
        if (pos >= c.lines[i].first) return i;
    return 0;
}

static int visibleLines(Wnd* w) {
    FontInst* f = ctlFont(w);
    return std::max(1, editRect(w).h() / std::max(1, f->height));
}

static void updateScroll(Wnd* w) {
    Control& c = *w->ctl;
    if (!isMulti(w)) return;
    int vis = visibleLines(w);
    int maxFirst = std::max(0, (int)c.lines.size() - vis);
    w->vscroll.min = 0;
    w->vscroll.max = std::max(0, (int)c.lines.size() - 1);
    if (c.firstLine > maxFirst) c.firstLine = maxFirst;
    w->vscroll.pos = c.firstLine;
    if (w->style & WS_VSCROLL) w->ncDirty = true;
}

static void caretPos(Wnd* w) {
    Control& c = *w->ctl;
    if (g_sys.focus != w->h) return;
    FontInst* f = ctlFont(w);
    Rect er = editRect(w);
    int ln = lineOf(c, c.selEnd);
    auto& L = c.lines[ln];
    int x = er.l + f->textWidth(displayText(w, c.text.substr(L.first, std::max(0, c.selEnd - L.first)))) - c.xoff;
    int y = er.t + (ln - c.firstLine) * f->height;
    g_sys.caretX = x;
    g_sys.caretY = y;
    g_sys.caretW = 1;
    g_sys.caretH = f->height;
}

static void ensureVisible(Wnd* w) {
    Control& c = *w->ctl;
    FontInst* f = ctlFont(w);
    int ln = lineOf(c, c.selEnd);
    int vis = visibleLines(w);
    if (isMulti(w)) {
        if (ln < c.firstLine) c.firstLine = ln;
        else if (ln >= c.firstLine + vis) c.firstLine = ln - vis + 1;
    } else {
        Rect er = editRect(w);
        int x = f->textWidth(displayText(w, c.text.substr(0, c.selEnd)));
        if (x - c.xoff > er.w() - 2) c.xoff = x - er.w() + er.w() / 3;
        if (x < c.xoff) c.xoff = std::max(0, x - er.w() / 3);
    }
    updateScroll(w);
    caretPos(w);
}

static void paintEdit(Wnd* w) {
    Control& c = *w->ctl;
    CtlPaint cp(w, (w->style & 0x800) ? WM_CTLCOLORSTATIC : WM_CTLCOLOREDIT, true);
    DC* dc = cp.dc;
    Rect r(0, 0, w->cr.w(), w->cr.h());
    fillRectDC(dc, r, cp.brush);
    FontInst* f = ctlFont(w);
    Rect er = editRect(w);
    int vis = visibleLines(w);
    int a = std::min(c.selStart, c.selEnd), b = std::max(c.selStart, c.selEnd);
    bool showSel = g_sys.focus == w->h || (w->style & 0x100);
    uint32_t tc = dc->textColor;
    Region save;
    dc->bkMode = 1;
    for (int i = 0; i <= vis && c.firstLine + i < (int)c.lines.size(); i++) {
        auto L = c.lines[c.firstLine + i];
        std::string s = displayText(w, c.text.substr(L.first, L.second));
        while (!s.empty() && (s.back() == '\r' || s.back() == '\n')) s.pop_back();
        int y = er.t + i * f->height;
        int x = er.l - c.xoff;
        Rect lr(er.l, y, er.r, y + f->height);
        DC tmp = *dc;
        dc->hasClip = true;
        dc->clip = Region(lr.inter(er));
        dc->textColor = isEnabledDeep(w) ? tc : 0x808080;
        textOutDC(dc, x, y, s);
        if (showSel && b > a) {
            int s0 = std::max(a, L.first), s1 = std::min(b, L.first + (int)s.size());
            if (s1 > s0) {
                int x0 = x + f->textWidth(s.substr(0, s0 - L.first));
                int x1 = x + f->textWidth(s.substr(0, s1 - L.first));
                fillC(dc, Rect(x0, y, x1, y + f->height), 0x800000);
                uint32_t saveTc = dc->textColor;
                dc->textColor = 0xffffff;
                textOutDC(dc, x0, y, s.substr(s0 - L.first, s1 - s0));
                dc->textColor = saveTc;
            }
        }
        dc->hasClip = tmp.hasClip;
        dc->clip = tmp.clip;
    }
    caretPos(w);
}

static void editChanged(Wnd* w) {
    Control& c = *w->ctl;
    c.modified = true;
    wrapLines(w);
    ensureVisible(w);
    invalidate(w, nullptr, true);
    notify(w, 0x400);  // EN_UPDATE
    notify(w, 0x300);  // EN_CHANGE
}

static void replaceSel(Wnd* w, const std::string& ins, bool notifyChange = true) {
    Control& c = *w->ctl;
    int a = std::min(c.selStart, c.selEnd), b = std::max(c.selStart, c.selEnd);
    std::string s = ins;
    if (w->style & 8) for (auto& ch : s) ch = (char)toupper((unsigned char)ch);
    if (w->style & 0x10) for (auto& ch : s) ch = (char)tolower((unsigned char)ch);
    if (!isMulti(w)) s.erase(std::remove_if(s.begin(), s.end(), [](char ch) { return ch == '\r' || ch == '\n'; }), s.end());
    int room = c.limit - ((int)c.text.size() - (b - a));
    if ((int)s.size() > room) {
        s = s.substr(0, std::max(0, room));
        notify(w, 0x501);  // EN_MAXTEXT
    }
    c.text.replace(a, b - a, s);
    c.selStart = c.selEnd = a + (int)s.size();
    if (notifyChange) editChanged(w);
    else { wrapLines(w); ensureVisible(w); invalidate(w, nullptr, true); }
}

static int posFromPoint(Wnd* w, int x, int y) {
    Control& c = *w->ctl;
    FontInst* f = ctlFont(w);
    Rect er = editRect(w);
    int ln = isMulti(w) ? c.firstLine + (y - er.t) / std::max(1, f->height) : 0;
    ln = std::max(0, std::min((int)c.lines.size() - 1, ln));
    auto L = c.lines[ln];
    std::string s = c.text.substr(L.first, L.second);
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n')) s.pop_back();
    int px = x - er.l + c.xoff;
    int acc = 0;
    for (int i = 0; i < (int)s.size(); i++) {
        int gw = f->glyph((uint8_t)displayText(w, s.substr(i, 1))[0]).adv;
        if (px < acc + gw / 2) return L.first + i;
        acc += gw;
    }
    return L.first + (int)s.size();
}

static uint32_t editProc(Wnd* w, uint32_t msg, uint32_t wp, uint32_t lp) {
    Control& c = *w->ctl;
    bool ro = w->style & 0x800;
    switch (msg) {
        case WM_CREATE:
            c.text = w->text;
            wrapLines(w);
            updateScroll(w);
            return 0;
        case WM_PAINT: paintEdit(w); return 0;
        case WM_ERASEBKGND: return 1;
        case WM_NCPAINT: {
            defWindowProc(w, msg, wp, lp);
            return 0;
        }
        case WM_SIZE: wrapLines(w); updateScroll(w); return 0;
        case WM_SETFONT: w->font = (uint16_t)wp; wrapLines(w); updateScroll(w); if (lp) invalidate(w, nullptr, true); return 0;
        case WM_GETDLGCODE: return isMulti(w) ? (0x0001 | 0x0002 | 0x0004 | 0x0080) : (0x0001 | 0x0080 | 0x0008);
        case WM_SETTEXT:
            c.text = g.str(lp);
            w->text = c.text;
            c.selStart = c.selEnd = 0;
            c.firstLine = 0;
            c.xoff = 0;
            c.modified = false;
            wrapLines(w);
            updateScroll(w);
            caretPos(w);
            invalidate(w, nullptr, true);
            notify(w, 0x300);
            return 1;
        case WM_GETTEXT: return (uint32_t)g.wstr(lp, c.text, wp);
        case WM_GETTEXTLENGTH: return (uint32_t)c.text.size();
        case WM_SETFOCUS:
            g_sys.caretWnd = w->h;
            g_sys.caretHide = 0;
            caretPos(w);
            if (!isMulti(w)) { c.selStart = 0; c.selEnd = (int)c.text.size(); }
            invalidate(w, nullptr, false);
            notify(w, 0x100);  // EN_SETFOCUS
            return 0;
        case WM_KILLFOCUS:
            if (g_sys.caretWnd == w->h) { g_sys.caretWnd = 0; g_sys.caretHide = 1; }
            invalidate(w, nullptr, false);
            notify(w, 0x200);
            return 0;
        case WM_LBUTTONDOWN: {
            setFocus(w->h);
            int p = posFromPoint(w, (int16_t)lp, (int16_t)(lp >> 16));
            if (!(wp & 4)) c.selStart = p;
            c.selEnd = p;
            c.dragging = true;
            g_sys.capture = w->h;
            caretPos(w);
            invalidate(w, nullptr, false);
            return 0;
        }
        case WM_MOUSEMOVE:
            if (c.dragging) {
                int p = posFromPoint(w, (int16_t)lp, (int16_t)(lp >> 16));
                if (p != c.selEnd) { c.selEnd = p; ensureVisible(w); invalidate(w, nullptr, false); }
            }
            return 0;
        case WM_LBUTTONUP:
            c.dragging = false;
            if (g_sys.capture == w->h) g_sys.capture = 0;
            return 0;
        case WM_LBUTTONDBLCLK: {
            int p = posFromPoint(w, (int16_t)lp, (int16_t)(lp >> 16));
            int a = p, b = p;
            while (a > 0 && c.text[a - 1] != ' ' && c.text[a - 1] != '\n') a--;
            while (b < (int)c.text.size() && c.text[b] != ' ' && c.text[b] != '\r') b++;
            c.selStart = a;
            c.selEnd = b;
            invalidate(w, nullptr, false);
            return 0;
        }
        case WM_CHAR: {
            if (ro) return 0;
            uint8_t ch = (uint8_t)wp;
            if (ch == 8) {
                if (c.selStart == c.selEnd && c.selEnd > 0) {
                    c.selStart = c.selEnd - 1;
                    if (c.selStart > 0 && c.text[c.selStart] == '\n' && c.text[c.selStart - 1] == '\r') c.selStart--;
                }
                replaceSel(w, "");
                return 0;
            }
            if (ch == 13) {
                if (isMulti(w)) replaceSel(w, "\r\n");
                return 0;
            }
            if (ch == 9 || ch == 27 || ch < 32) return 0;
            replaceSel(w, std::string(1, (char)ch));
            return 0;
        }
        case WM_KEYDOWN: {
            bool shift = g_sys.keyState[0x10];
            int p = c.selEnd;
            int ln = lineOf(c, p);
            switch (wp) {
                case 0x25: p = std::max(0, p - 1); if (p > 0 && c.text[p] == '\n' && c.text[p - 1] == '\r') p--; break;
                case 0x27: if (p < (int)c.text.size()) { p++; if (p < (int)c.text.size() && c.text[p - 1] == '\r' && c.text[p] == '\n') p++; } break;
                case 0x24: p = c.lines[ln].first; break;
                case 0x23: { auto L = c.lines[ln]; p = L.first + L.second; while (p > L.first && (c.text[p - 1] == '\n' || c.text[p - 1] == '\r')) p--; break; }
                case 0x26: case 0x28: case 0x21: case 0x22: {
                    if (!isMulti(w)) return 0;
                    int d = wp == 0x26 ? -1 : wp == 0x28 ? 1 : wp == 0x21 ? -visibleLines(w) : visibleLines(w);
                    int nl = std::max(0, std::min((int)c.lines.size() - 1, ln + d));
                    FontInst* f = ctlFont(w);
                    int x = f->textWidth(c.text.substr(c.lines[ln].first, p - c.lines[ln].first));
                    Rect er = editRect(w);
                    p = posFromPoint(w, er.l + x - c.xoff, er.t + (nl - c.firstLine) * f->height);
                    if (nl < c.firstLine || nl >= c.firstLine + visibleLines(w)) {
                        c.firstLine = std::max(0, nl - (d < 0 ? 0 : visibleLines(w) - 1));
                        p = posFromPoint(w, er.l + x - c.xoff, er.t + (nl - c.firstLine) * f->height);
                    }
                    break;
                }
                case 0x2e:  // delete
                    if (ro) return 0;
                    if (c.selStart == c.selEnd && c.selEnd < (int)c.text.size()) {
                        c.selEnd++;
                        if (c.selEnd < (int)c.text.size() && c.text[c.selEnd - 1] == '\r' && c.text[c.selEnd] == '\n') c.selEnd++;
                    }
                    replaceSel(w, "");
                    return 0;
                default: return 0;
            }
            c.selEnd = p;
            if (!shift) c.selStart = p;
            ensureVisible(w);
            invalidate(w, nullptr, false);
            return 0;
        }
        case WM_VSCROLL: {
            int vis = visibleLines(w);
            int old = c.firstLine;
            switch (wp & 0xffff) {
                case 0: c.firstLine--; break;
                case 1: c.firstLine++; break;
                case 2: c.firstLine -= vis; break;
                case 3: c.firstLine += vis; break;
                case 4: case 5: c.firstLine = (int16_t)(wp >> 16); break;
                case 6: c.firstLine = 0; break;
                case 7: c.firstLine = (int)c.lines.size(); break;
            }
            c.firstLine = std::max(0, std::min(c.firstLine, std::max(0, (int)c.lines.size() - vis)));
            updateScroll(w);
            if (old != c.firstLine) { invalidate(w, nullptr, true); notify(w, 0x602); }
            caretPos(w);
            return 0;
        }
        case UIM_SETSCROLL: return 0;
        case 0xb0: {  // EM_GETSEL
            int a = std::min(c.selStart, c.selEnd), b = std::max(c.selStart, c.selEnd);
            if (wp) g.wd(wp, (uint32_t)a);
            if (lp) g.wd(lp, (uint32_t)b);
            return ((uint32_t)b << 16) | (uint16_t)a;
        }
        case 0xb1: {  // EM_SETSEL (Win32: wParam = start, lParam = end)
            int a = (int32_t)wp, b = (int32_t)lp;
            int n = (int)c.text.size();
            if (a == -1) { c.selStart = c.selEnd; return 1; }
            if (b == -1 || b > n) b = n;
            if (a > n) a = n;
            if (a < 0) a = 0;
            c.selStart = a;
            c.selEnd = b;
            ensureVisible(w);
            invalidate(w, nullptr, false);
            return 1;
        }
        case 0xb2: writeRect(lp, editRect(w)); return 0;  // EM_GETRECT
        case 0xb5: {  // EM_SCROLL
            editProc(w, WM_VSCROLL, wp, 0);
            return 1;
        }
        case 0xb6: {  // EM_LINESCROLL: wParam = horizontal chars, lParam = lines
            c.firstLine = std::max(0, std::min((int)c.lines.size() - 1, c.firstLine + (int32_t)lp));
            updateScroll(w);
            invalidate(w, nullptr, true);
            caretPos(w);
            return 1;
        }
        case 0xb7: ensureVisible(w); invalidate(w, nullptr, false); return 1;  // EM_SCROLLCARET
        case 0xb8: return c.modified;                       // EM_GETMODIFY
        case 0xb9: c.modified = wp != 0; return 0;          // EM_SETMODIFY
        case 0xba: return (uint32_t)c.lines.size();         // EM_GETLINECOUNT
        case 0xbb: {                                        // EM_LINEINDEX
            int ln = (int32_t)wp;
            if (ln == -1) ln = lineOf(c, c.selEnd);
            if (ln < 0 || ln >= (int)c.lines.size()) return (uint32_t)-1;
            return (uint32_t)c.lines[ln].first;
        }
        case 0xc1: {  // EM_LINELENGTH
            int pos = (int32_t)wp;
            int ln = pos < 0 ? lineOf(c, c.selEnd) : lineOf(c, pos);
            auto L = c.lines[ln];
            int len = L.second;
            while (len > 0 && (c.text[L.first + len - 1] == '\n' || c.text[L.first + len - 1] == '\r')) len--;
            return (uint32_t)len;
        }
        case 0xc2: {  // EM_REPLACESEL
            replaceSel(w, g.str(lp));
            return 0;
        }
        case 0xc4: {  // EM_GETLINE
            int ln = (int)wp;
            if (ln < 0 || ln >= (int)c.lines.size()) return 0;
            auto L = c.lines[ln];
            std::string s = c.text.substr(L.first, L.second);
            while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
            uint16_t max = g.rw(lp);
            s = s.substr(0, max);
            g.wrbuf(lp, s.data(), s.size());
            return (uint32_t)s.size();
        }
        case 0xc5: c.limit = wp ? (int)wp : 30000; return 0;  // EM_LIMITTEXT
        case 0xc6: return 0;                                 // EM_CANUNDO
        case 0xc7: return 0;                                 // EM_UNDO
        case 0xc8: return 1;                                 // EM_FMTLINES
        case 0xc9: {                                         // EM_LINEFROMCHAR
            int pos = (int32_t)wp;
            if (pos < 0) pos = std::min(c.selStart, c.selEnd);
            return (uint32_t)lineOf(c, pos);
        }
        case 0xce: return (uint32_t)c.firstLine;             // EM_GETFIRSTVISIBLELINE
        case 0xcf:                                           // EM_SETREADONLY
            if (wp) w->style |= 0x800; else w->style &= ~0x800u;
            return 1;
    }
    return defWindowProc(w, msg, wp, lp);
}

// ---------------------------------------------------------------------------
// LISTBOX (single selection, optionally sorted)
static uint32_t listProc(Wnd* w, uint32_t msg, uint32_t wp, uint32_t lp) {
    Control& c = *w->ctl;
    FontInst* f = ctlFont(w);
    int ih = f->height;
    int vis = std::max(1, w->cr.h() / ih);
    auto scrollUpdate = [&]() {
        w->vscroll.min = 0;
        w->vscroll.max = std::max(0, (int)c.items.size() - vis);
        c.top = std::max(0, std::min(c.top, w->vscroll.max));
        w->vscroll.pos = c.top;
        w->ncDirty = true;
    };
    auto find = [&](int start, const std::string& s, bool exact) -> int {
        int n = (int)c.items.size();
        std::string us = upper(s);
        for (int k = 0; k < n; k++) {
            int i = (start + 1 + k) % std::max(n, 1);
            std::string ui = upper(c.items[i]);
            if (exact ? ui == us : ui.compare(0, us.size(), us) == 0) return i;
        }
        return -1;
    };
    switch (msg) {
        case WM_PAINT: {
            CtlPaint cp(w, WM_CTLCOLORLISTBOX, true);
            DC* dc = cp.dc;
            Rect r(0, 0, w->cr.w(), w->cr.h());
            fillRectDC(dc, r, cp.brush);
            dc->bkMode = 1;
            for (int i = 0; i < vis + 1 && c.top + i < (int)c.items.size(); i++) {
                int idx = c.top + i;
                Rect ir(0, i * ih, r.r, (i + 1) * ih);
                if (idx == c.cur) { fillC(dc, ir, 0x800000); dc->textColor = 0xffffff; }
                else dc->textColor = 0;
                drawTextDC(dc, c.items[idx], Rect(ir.l + 2, ir.t, ir.r, ir.b), 0x820);
                if (idx == c.cur && g_sys.focus == w->h) focusRect(dc, ir);
            }
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        case WM_GETDLGCODE: return 0x0001;
        case WM_SETFONT: w->font = (uint16_t)wp; return 0;
        case WM_SETFOCUS: case WM_KILLFOCUS: invalidate(w, nullptr, false); notify(w, msg == WM_SETFOCUS ? 4 : 5); return 0;
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK: {
            setFocus(w->h);
            int idx = c.top + (int16_t)(lp >> 16) / ih;
            if (idx >= 0 && idx < (int)c.items.size()) {
                c.cur = idx;
                invalidate(w, nullptr, true);
                if (w->style & 1) notify(w, 1);                                 // LBN_SELCHANGE
                if (msg == WM_LBUTTONDBLCLK && (w->style & 1)) notify(w, 2);   // LBN_DBLCLK
            }
            return 0;
        }
        case WM_KEYDOWN: {
            int n = (int)c.items.size();
            if (!n) return 0;
            int old = c.cur;
            if (wp == 0x26) c.cur = std::max(0, c.cur - 1);
            else if (wp == 0x28) c.cur = std::min(n - 1, c.cur + 1);
            else if (wp == 0x21) c.cur = std::max(0, c.cur - vis);
            else if (wp == 0x22) c.cur = std::min(n - 1, c.cur + vis);
            else if (wp == 0x24) c.cur = 0;
            else if (wp == 0x23) c.cur = n - 1;
            else return 0;
            if (c.cur < c.top) c.top = c.cur;
            if (c.cur >= c.top + vis) c.top = c.cur - vis + 1;
            scrollUpdate();
            if (old != c.cur) { invalidate(w, nullptr, true); if (w->style & 1) notify(w, 1); }
            return 0;
        }
        case WM_VSCROLL: {
            switch (wp & 0xffff) {
                case 0: c.top--; break;
                case 1: c.top++; break;
                case 2: c.top -= vis; break;
                case 3: c.top += vis; break;
                case 4: case 5: c.top = (int16_t)(wp >> 16); break;
            }
            scrollUpdate();
            invalidate(w, nullptr, true);
            return 0;
        }
        case 0x180: case 0x181: {  // LB_ADDSTRING / LB_INSERTSTRING
            std::string s = g.str(lp);
            int at = msg == 0x181 ? ((int32_t)wp < 0 ? (int)c.items.size() : std::min((int)wp, (int)c.items.size())) : (int)c.items.size();
            if (msg == 0x180 && (w->style & 2)) {
                at = 0;
                while (at < (int)c.items.size() && upper(c.items[at]) < upper(s)) at++;
            }
            c.items.insert(c.items.begin() + at, s);
            c.itemData.insert(c.itemData.begin() + at, 0);
            scrollUpdate();
            invalidate(w, nullptr, true);
            return (uint32_t)at;
        }
        case 0x182: {  // LB_DELETESTRING
            if (wp >= c.items.size()) return (uint32_t)-1;
            c.items.erase(c.items.begin() + wp);
            c.itemData.erase(c.itemData.begin() + wp);
            if (c.cur >= (int)c.items.size()) c.cur = (int)c.items.size() - 1;
            scrollUpdate();
            invalidate(w, nullptr, true);
            return (uint32_t)c.items.size();
        }
        case 0x184: c.items.clear(); c.itemData.clear(); c.cur = -1; c.top = 0; scrollUpdate(); invalidate(w, nullptr, true); return 0;  // LB_RESETCONTENT
        case 0x186: {  // LB_SETCURSEL
            c.cur = (int32_t)wp < (int)c.items.size() ? (int32_t)wp : -1;
            if (c.cur >= 0 && c.cur < c.top) c.top = c.cur;
            if (c.cur >= c.top + vis) c.top = c.cur - vis + 1;
            scrollUpdate();
            invalidate(w, nullptr, true);
            return c.cur < 0 ? (uint32_t)-1 : (uint32_t)c.cur;
        }
        case 0x188: return (uint32_t)c.cur;  // LB_GETCURSEL (-1 if none)
        case 0x187: return (int)wp == c.cur ? 1 : 0;  // LB_GETSEL
        case 0x189: {  // LB_GETTEXT
            if (wp >= c.items.size()) return (uint32_t)-1;
            g.wstr(lp, c.items[wp], c.items[wp].size() + 1);
            return (uint32_t)c.items[wp].size();
        }
        case 0x18a: return wp < c.items.size() ? (uint32_t)c.items[wp].size() : (uint32_t)-1;  // LB_GETTEXTLEN
        case 0x18b: return (uint32_t)c.items.size();                                           // LB_GETCOUNT
        case 0x18c: {  // LB_SELECTSTRING
            int i = find((int32_t)wp, g.str(lp), false);
            if (i >= 0) { c.cur = i; invalidate(w, nullptr, true); }
            return (uint32_t)i;
        }
        case 0x18e: return (uint32_t)c.top;  // LB_GETTOPINDEX
        case 0x18f: return (uint32_t)find((int32_t)wp, g.str(lp), false);  // LB_FINDSTRING
        case 0x1a2: return (uint32_t)find((int32_t)wp, g.str(lp), true);   // LB_FINDSTRINGEXACT
        case 0x197: c.top = (int)wp; scrollUpdate(); invalidate(w, nullptr, true); return 0;  // LB_SETTOPINDEX
        case 0x199: return wp < c.itemData.size() ? c.itemData[wp] : (uint32_t)-1;  // LB_GETITEMDATA
        case 0x19a: if (wp < c.itemData.size()) c.itemData[wp] = lp; return 0;    // LB_SETITEMDATA
        case 0x1a1: return (uint32_t)ih;  // LB_GETITEMHEIGHT
    }
    return defWindowProc(w, msg, wp, lp);
}

// ---------------------------------------------------------------------------
// SCROLLBAR control
static Rect sbRect(Wnd* w) { return Rect(w->cr.l, w->cr.t, w->cr.r, w->cr.b); }

static uint32_t scrollProc(Wnd* w, uint32_t msg, uint32_t wp, uint32_t lp) {
    Control& c = *w->ctl;
    bool vert = (w->style & 1) != 0;
    ScrollInfo& si = c.sb;
    auto notifyParent = [&](uint32_t code, int pos) {
        sendMessage(w->parent, vert ? WM_VSCROLL : WM_HSCROLL, MAKELONG(code, (uint32_t)pos), w->h);
    };
    switch (msg) {
        case WM_PAINT: {
            Region vis = visibleRegion(w, true);
            std::vector<uint32_t> save = g_sys.screen;
            drawScrollBar(sbRect(w), vert, si, isEnabledDeep(w));
            Region keep = Region(Rect(0, 0, Sys::W, Sys::H)).subtract(vis);
            for (auto& kr : keep.rects)
                for (int y = kr.t; y < kr.b; y++) memcpy(&g_sys.screen[y * Sys::W + kr.l], &save[y * Sys::W + kr.l], kr.w() * 4);
            w->invalid = Region();
            w->erase = false;
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        case WM_GETDLGCODE: return 0;
        case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: {
            if (!isEnabledDeep(w)) return 0;
            Rect r = sbRect(w);
            int x = (int16_t)lp + r.l, y = (int16_t)(lp >> 16) + r.t;
            int sz = vert ? r.w() : r.h();
            int p = vert ? y - r.t : x - r.l;
            int len = vert ? r.h() : r.w();
            int range = si.max - si.min;
            int track = len - 2 * sz;
            int thumb = range > 0 ? sz + (int)((int64_t)(si.pos - si.min) * (track - sz) / range) : sz;
            int code;
            if (p < sz) code = 0;
            else if (p >= len - sz) code = 1;
            else if (p < thumb) code = 2;
            else if (p >= thumb + sz) code = 3;
            else {
                int startP = p, startPos = si.pos;
                for (;;) {
                    pumpHost(10);
                    int np = vert ? g_sys.mouseY - r.t : g_sys.mouseX - r.l;
                    int pos = startPos + (track - sz > 0 ? (np - startP) * range / (track - sz) : 0);
                    pos = std::max(si.min, std::min(si.max, pos));
                    notifyParent(5, pos);  // SB_THUMBTRACK
                    if (!(g_sys.mouseButtons & 1)) { notifyParent(4, pos); break; }  // SB_THUMBPOSITION
                    present();
                    if (!emu::cpu->fault.empty()) return 0;
                }
                notifyParent(8, si.pos);
                return 0;
            }
            uint32_t next = nowMs() + 350;
            notifyParent((uint32_t)code, si.pos);
            for (;;) {
                pumpHost(10);
                if (!(g_sys.mouseButtons & 1)) break;
                if (nowMs() >= next) { notifyParent((uint32_t)code, si.pos); next = nowMs() + 50; }
                present();
                if (!emu::cpu->fault.empty()) return 0;
            }
            notifyParent(8, si.pos);  // SB_ENDSCROLL
            return 0;
        }
        case WM_ENABLE: invalidate(w, nullptr, false); return 0;
        case UIM_SETSCROLL: {  // wp: 0 pos, 1 range (lp = MAKELONG(min,max)); returns old pos
            int old = si.pos;
            if (wp == 0) si.pos = std::max(si.min, std::min(si.max, (int)(int32_t)lp));
            else { si.min = (int16_t)lp; si.max = (int16_t)(lp >> 16); si.pos = std::max(si.min, std::min(si.max, si.pos)); }
            invalidate(w, nullptr, false);
            return (uint32_t)old;
        }
        case UIM_GETSCROLL: return wp == 0 ? (uint32_t)si.pos : wp == 1 ? (uint32_t)si.min : (uint32_t)si.max;
        case 0xe0: { int old = si.pos; si.pos = std::max(si.min, std::min(si.max, (int)(int32_t)wp)); if (lp) invalidate(w, nullptr, false); return (uint32_t)old; }  // SBM_SETPOS
        case 0xe1: return (uint32_t)si.pos;  // SBM_GETPOS
        case 0xe2: case 0xe6: si.min = (int32_t)wp; si.max = (int32_t)lp; si.pos = std::max(si.min, std::min(si.max, si.pos)); invalidate(w, nullptr, false); return 0;
        case 0xe3: if (wp) g.wd(wp, (uint32_t)si.min); if (lp) g.wd(lp, (uint32_t)si.max); return 0;  // SBM_GETRANGE
    }
    return defWindowProc(w, msg, wp, lp);
}

// ---------------------------------------------------------------------------
// dialog window procedure
uint32_t defDlgProc(Wnd* w, uint32_t msg, uint32_t wp, uint32_t lp) {
    uint32_t r = 0;
    uint16_t h = w->h;
    if (w->ctl && w->ctl->nativeDlg) r = w->ctl->nativeDlg(w, msg, wp, lp);
    else if (w->dlgProc) {
        w->dlgMsgResult = 0;
        r = callWndProc(w->dlgProc, h, msg, wp, lp);
    }
    w = wndGet(h);
    if (!w) return 0;
    if (r) {
        // the dialog procedure handled it; some messages return their result directly, others via DWL_MSGRESULT
        switch (msg) {
            case WM_CTLCOLORMSGBOX: case WM_CTLCOLOREDIT: case WM_CTLCOLORLISTBOX: case WM_CTLCOLORBTN:
            case WM_CTLCOLORDLG: case WM_CTLCOLORSCROLLBAR: case WM_CTLCOLORSTATIC: case WM_INITDIALOG:
            case WM_QUERYNEWPALETTE:
                return r;
        }
        return w->dlgMsgResult ? w->dlgMsgResult : r;
    }
    switch (msg) {
        case WM_ERASEBKGND: {
            DC* dc = dcGet((uint16_t)wp);
            if (dc) {
                uint32_t br = sendMessage(h, WM_CTLCOLORDLG, wp, h);
                fillRectDC(dc, Rect(0, 0, w->cr.w(), w->cr.h()), br ? br : 16);
            }
            return 1;
        }
        case WM_CLOSE: postMessage(h, WM_COMMAND, MAKELONG(2, 0), 0); return 0;
        case WM_INITDIALOG: return 1;
        case WM_SETFOCUS:
            if (w->dlgFocusSave && wndGet(w->dlgFocusSave)) setFocus(w->dlgFocusSave);
            return 0;
        case WM_PAINT: {
            defaultPaint(w);
            return 0;
        }
        case 0x400: return MAKELONG(w->defId, 0x534b);  // DM_GETDEFID
        case 0x401: w->defId = (uint16_t)wp; return 1;  // DM_SETDEFID
    }
    return defWindowProc(w, msg, wp, lp);
}

uint32_t nativeControlProc(Wnd* w, uint32_t msg, uint32_t wp, uint32_t lp) {
    if (msg == UIM_ALLOC) {
        w->ctl.reset(new Control());
        std::string n = upper(w->cls->name);
        if (n == "BUTTON") w->ctl->kind = K_BUTTON;
        else if (n == "STATIC") w->ctl->kind = K_STATIC;
        else if (n == "EDIT") w->ctl->kind = K_EDIT;
        else if (n == "LISTBOX") w->ctl->kind = K_LISTBOX;
        else if (n == "SCROLLBAR") w->ctl->kind = K_SCROLLBAR;
        else if (n == "#32770") w->ctl->kind = K_DIALOG;
        if (w->ctl->kind == K_BUTTON) {
            int t = w->style & 0x0f;
            if ((t == 2 || t == 3 || t == 5 || t == 6) && false) {}
        }
        return 0;
    }
    if (!w->ctl) return defWindowProc(w, msg, wp, lp);
    switch (w->ctl->kind) {
        case K_BUTTON: return buttonProc(w, msg, wp, lp);
        case K_STATIC: return staticProc(w, msg, wp, lp);
        case K_EDIT: return editProc(w, msg, wp, lp);
        case K_LISTBOX: return listProc(w, msg, wp, lp);
        case K_SCROLLBAR: return scrollProc(w, msg, wp, lp);
        case K_DIALOG: return defDlgProc(w, msg, wp, lp);
        default: return defWindowProc(w, msg, wp, lp);
    }
}

void setNativeDlg(Wnd* w, std::function<uint32_t(Wnd*, uint32_t, uint32_t, uint32_t)> fn) {
    if (w->ctl) w->ctl->nativeDlg = std::move(fn);
}

int buttonCheck(Wnd* w) { return (w && w->ctl) ? w->ctl->check : 0; }
void buttonSetCheck(Wnd* w, int v) {
    if (w && w->ctl && w->ctl->check != v) { w->ctl->check = v; invalidate(w, nullptr, false); }
}

void registerBuiltinClasses() {
    uint32_t proc = makeNativeWndProc(nativeControlProc);
    for (const char* name : {"BUTTON", "STATIC", "EDIT", "LISTBOX", "SCROLLBAR", "#32770"}) {
        auto c = std::make_unique<WndClass>();
        c->name = name;
        c->builtin = true;
        c->style = 8;  // CS_DBLCLKS
        c->wndProc = proc;
        if (std::string(name) == "#32770") c->wndExtra = 30;  // DLGWINDOWEXTRA
        g_sys.classes[name] = std::move(c);
    }
}

}  // namespace ui

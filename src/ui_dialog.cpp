// Dialog boxes (Win32 templates), message boxes, the dialog API and the Open/Save common dialogs.
// Converted from The Yukon Trail port's Windows 3.1 dialog code.
#include <algorithm>
#include <cstring>

#include "host.h"
#include "ui.h"

namespace ui {

void setNativeDlg(Wnd* w, std::function<uint32_t(Wnd*, uint32_t, uint32_t, uint32_t)> fn);
int buttonCheck(Wnd* w);
void buttonSetCheck(Wnd* w, int v);
uint32_t defDlgProc(Wnd* w, uint32_t msg, uint32_t wp, uint32_t lp);

Wnd* dlgItem(Wnd* dlg, uint32_t id) {
    if (!dlg) return nullptr;
    for (uint16_t h : dlg->children) {
        Wnd* c = wndGet(h);
        if (c && c->id == id) return c;
    }
    return nullptr;
}

void endDialog(Wnd* w, int result) {
    if (!w) return;
    w->dlgEnded = true;
    w->dlgResult = result;
}

static std::vector<uint16_t> tabOrder(Wnd* dlg) {
    // children are stored topmost-first, which for child windows is creation order
    return dlg->children;
}

static void dlgSetFocus(Wnd* dlg, uint16_t h) {
    Wnd* c = wndGet(h);
    if (!c) return;
    setFocus(h);
    dlg->dlgFocusSave = h;
    // single-line edits select all on focus (done in WM_SETFOCUS)
}

static uint16_t nextTab(Wnd* dlg, uint16_t from, bool back) {
    auto v = tabOrder(dlg);
    if (v.empty()) return 0;
    int n = (int)v.size();
    int i = (int)(std::find(v.begin(), v.end(), from) - v.begin());
    if (i >= n) i = back ? 0 : n - 1;
    for (int k = 1; k <= n; k++) {
        int j = back ? (i - k + n * 2) % n : (i + k) % n;
        Wnd* c = wndGet(v[j]);
        if (c && isVisible(c) && !(c->style & WS_DISABLED) && (c->style & WS_TABSTOP)) return v[j];
    }
    return from;
}

static uint16_t defaultButton(Wnd* dlg) {
    if (dlg->defId != 1 && dlgItem(dlg, dlg->defId)) return dlg->defId;
    for (uint16_t h : dlg->children) {
        Wnd* c = wndGet(h);
        if (c && c->cls && upper(c->cls->name) == "BUTTON" && (c->style & 0x0f) == 1) return (uint16_t)c->id;
    }
    return 1;
}

bool isDialogMessage(Wnd* dlg, Msg& m) {
    if (!dlg) return false;
    Wnd* target = wndGet(m.hwnd);
    if (!target) return false;
    if (target != dlg && !(target->style & WS_CHILD && target->parent == dlg->h)) return false;
    if (m.message == WM_KEYDOWN) {
        uint32_t code = sendMessage(m.hwnd, WM_GETDLGCODE, 0, 0);
        switch (m.wParam) {
            case 0x09:
                if (code & 0x0002) break;  // DLGC_WANTTAB
                dlgSetFocus(dlg, nextTab(dlg, g_sys.focus, g_sys.keyState[0x10]));
                return true;
            case 0x0d:
                if (code & 0x0004) break;  // DLGC_WANTALLKEYS
                {
                    uint16_t id = defaultButton(dlg);
                    Wnd* fw = wndGet(g_sys.focus);
                    if (fw && fw->cls && upper(fw->cls->name) == "BUTTON" && ((fw->style & 0x0f) <= 1)) id = (uint16_t)fw->id;
                    Wnd* b = dlgItem(dlg, id);
                    if (b && (b->style & WS_DISABLED)) return true;
                    sendMessage(dlg->h, WM_COMMAND, MAKELONG(id, 0), b ? b->h : 0);
                }
                return true;
            case 0x1b: {
                Wnd* b = dlgItem(dlg, 2);
                sendMessage(dlg->h, WM_COMMAND, MAKELONG(2, 0), b ? b->h : 0);
                return true;
            }
            case 0x25: case 0x26: case 0x27: case 0x28:
                if (code & 0x0001) break;  // DLGC_WANTARROWS
                if (code & 0x0040) {       // radio buttons: move within group
                    uint16_t nx = nextTab(dlg, m.hwnd, m.wParam == 0x25 || m.wParam == 0x26);
                    (void)nx;
                    auto v = tabOrder(dlg);
                    int n = (int)v.size();
                    int i = (int)(std::find(v.begin(), v.end(), m.hwnd) - v.begin());
                    bool back = m.wParam == 0x25 || m.wParam == 0x26;
                    for (int k = 1; k < n; k++) {
                        int j = back ? (i - k + n) % n : (i + k) % n;
                        Wnd* c = wndGet(v[j]);
                        if (c && c->cls && upper(c->cls->name) == "BUTTON" && ((c->style & 0x0f) == 4 || (c->style & 0x0f) == 9) && !(c->style & WS_DISABLED)) {
                            dlgSetFocus(dlg, v[j]);
                            if ((c->style & 0x0f) == 9) {
                                for (uint16_t h : v) { Wnd* o = wndGet(h); if (o && o->cls && upper(o->cls->name) == "BUTTON" && (o->style & 0x0f) == 9) buttonSetCheck(o, 0); }
                                buttonSetCheck(c, 1);
                            }
                            sendMessage(dlg->h, WM_COMMAND, MAKELONG(c->id, 0), c->h);
                            break;
                        }
                    }
                    return true;
                }
                break;
        }
    }
    translateMessage(m);
    dispatchMessage(m);
    return true;
}

// ---------------------------------------------------------------------------
// templates
struct TmplReader {
    const std::vector<uint8_t>& d;
    size_t p = 0;
    uint16_t w16() { uint16_t v = p + 2 <= d.size() ? (uint16_t)(d[p] | (d[p + 1] << 8)) : 0; p += 2; return v; }
    uint32_t w32() { uint32_t lo = w16(); return lo | ((uint32_t)w16() << 16); }
    std::string wsz() {
        std::string s;
        for (;;) {
            uint16_t c = w16();
            if (!c || p > d.size()) break;
            s.push_back(c < 256 ? (char)c : '?');
        }
        return s;
    }
    // sz_Or_Ord: returns "#n" for an ordinal, "" for none
    std::string szOrOrd() {
        if (p + 2 > d.size()) return "";
        uint16_t first = (uint16_t)(d[p] | (d[p + 1] << 8));
        if (first == 0xffff) { p += 2; return "#" + std::to_string(w16()); }
        return wsz();
    }
    void align4() { p = (p + 3) & ~(size_t)3; }
};

static std::shared_ptr<FontInst> g_lastDlgFont;

uint16_t createDialog(uint32_t hInst, const std::vector<uint8_t>& t, uint16_t owner, uint32_t dlgProc, uint32_t param,
                      std::function<uint32_t(Wnd*, uint32_t, uint32_t, uint32_t)> nativeDlg, uint16_t* focusOut) {
    if (t.size() < 18) return 0;
    TmplReader r{t};
    bool ex = r.d[2] == 0xff && r.d[3] == 0xff;
    uint32_t style, exStyle;
    if (ex) { r.w16(); r.w16(); r.w32(); exStyle = r.w32(); style = r.w32(); }
    else { style = r.w32(); exStyle = r.w32(); }
    int count = r.w16();
    int x = (int16_t)r.w16(), y = (int16_t)r.w16(), cx = (int16_t)r.w16(), cy = (int16_t)r.w16();
    std::string menu = r.szOrOrd();
    std::string cls = r.szOrOrd();
    std::string caption = r.wsz();
    uint16_t hfont = 0;
    int baseX = 6, baseY = 13;  // MS Sans Serif 8 dialog base units
    if (style & 0x40) {  // DS_SETFONT
        int pt = r.w16();
        if (ex) { r.w16(); r.w16(); }
        std::string face = r.wsz();
        uint8_t lf[50] = {};
        int h = -(pt * 96 + 36) / 72;
        lf[0] = (uint8_t)h; lf[1] = (uint8_t)(h >> 8);
        lf[8] = 0x90; lf[9] = 1;  // 400
        strncpy((char*)&lf[18], face.c_str(), 31);
        auto o = std::make_unique<GdiObj>();
        o->type = GdiType::Font;
        o->logfont.assign(lf, lf + 50);
        o->font = fontCreate(lf);
        std::string uf = upper(face);
        if (!(pt == 8 && (uf == "MS SANS SERIF" || uf == "MS SHELL DLG" || uf == "HELV"))) {
            baseX = std::max(1, o->font->avgWidth);
            baseY = std::max(1, o->font->height);
        }
        hfont = gdiAdd(std::move(o));
    }
    auto dx = [&](int v) { return (v * baseX + 2) / 4; };
    auto dy = [&](int v) { return (v * baseY + 4) / 8; };
    Wnd* ow = wndGet(owner);
    uint32_t wstyle = style & ~0x40u & ~WS_VISIBLE & ~0xffu;
    if (!(wstyle & WS_CHILD)) wstyle |= WS_POPUP;
    if (style & 0x80) wstyle |= WS_DLGFRAME;  // DS_MODALFRAME
    std::string clsName = "#32770";
    if (!cls.empty() && cls[0] != '#') clsName = cls;
    uint16_t h = createWindow(exStyle | ((style & 0x80) ? WS_EX_DLGMODALFRAME : 0), clsName, caption, wstyle, 0, 0, 200, 200,
                              owner, 0, hInst, 0);  // large enough that the frame size can be measured
    Wnd* dlg = wndGet(h);
    if (!dlg) return 0;
    dlg->isDialog = true;
    dlg->dlgProc = dlgProc;
    if (!dlg->ctl && clsName != "#32770") {
        // an application dialog class: its window procedure normally calls DefDlgProc
    }
    if (nativeDlg) setNativeDlg(dlg, nativeDlg);
    if (!menu.empty()) {
        uint32_t mname = menu[0] == '#' ? (uint32_t)std::stoul(menu.substr(1)) : 0;
        if (mname) { auto res = loadResource(hInst, 4, mname); if (!res.empty()) dlg->hmenu = menuLoad(res); }
    }
    // client size -> window size and position
    recalcClient(dlg);
    int ncx = dlg->wr.w() - dlg->cr.w(), ncy = dlg->wr.h() - dlg->cr.h();
    int W = dx(cx) + ncx, H = dy(cy) + ncy;
    int wx = dx(x), wy = dy(y);
    if (style & 0x0800) { wx = (Sys::W - W) / 2; wy = (Sys::H - H) / 2; }  // DS_CENTER
    else if (ow && !(style & 0x01) && !(wstyle & WS_CHILD)) { Wnd* top = ow; wx += top->cr.l; wy += top->cr.t; }
    if (!(wstyle & WS_CHILD)) {
        wx = std::max(0, std::min(wx, Sys::W - W));
        wy = std::max(0, std::min(wy, Sys::H - H));
    }
    moveWindow(dlg, wx, wy, W, H, false);
    dlg->font = hfont;
    // controls
    uint16_t firstTab = 0;
    for (int i = 0; i < count; i++) {
        r.align4();
        if (r.p + 18 > t.size()) break;
        uint32_t cst, cex, id;
        int ix, iy, icx, icy;
        if (ex) {
            r.w32(); cex = r.w32(); cst = r.w32();
            ix = (int16_t)r.w16(); iy = (int16_t)r.w16(); icx = (int16_t)r.w16(); icy = (int16_t)r.w16();
            id = r.w32();
        } else {
            cst = r.w32(); cex = r.w32();
            ix = (int16_t)r.w16(); iy = (int16_t)r.w16(); icx = (int16_t)r.w16(); icy = (int16_t)r.w16();
            id = r.w16();
        }
        std::string ccls = r.szOrOrd();
        if (!ccls.empty() && ccls[0] == '#') {
            static const char* names[] = {"BUTTON", "EDIT", "STATIC", "LISTBOX", "SCROLLBAR", "COMBOBOX"};
            int k = std::stoi(ccls.substr(1)) - 0x80;
            ccls = (k >= 0 && k < 6) ? names[k] : "STATIC";
        }
        std::string text = r.szOrOrd();
        int extra = r.w16();
        r.p += extra;
        std::string uc = upper(ccls);
        if (uc == "EDIT" || uc == "LISTBOX") {
            // Windows 95 3-D look: bordered edits and list boxes get a sunken client edge
            if (cst & WS_BORDER) { cst &= ~WS_BORDER; cex |= WS_EX_CLIENTEDGE; }
        }
        uint16_t ch = createWindow(cex, ccls, text, cst | WS_CHILD, dx(ix), dy(iy), dx(icx), dy(icy), h, id, hInst, 0);
        Wnd* cw = wndGet(ch);
        if (!cw) { emu::log("dialog: could not create control class '%s'", ccls.c_str()); continue; }
        if (hfont) sendMessage(ch, WM_SETFONT, hfont, 0);
        if (!firstTab && (cst & WS_TABSTOP) && !(cst & WS_DISABLED)) firstTab = ch;
    }
    if (focusOut) *focusOut = firstTab;
    uint32_t res = sendMessage(h, WM_INITDIALOG, firstTab, param);
    dlg = wndGet(h);
    if (!dlg) return 0;
    if (res && firstTab && wndGet(firstTab)) dlgSetFocus(dlg, firstTab);
    else if (!g_sys.focus || !wndGet(g_sys.focus)) dlg->dlgFocusSave = firstTab;
    if (g_sys.focus) dlg->dlgFocusSave = g_sys.focus;
    if (style & WS_VISIBLE) showWindow(dlg, 5);
    return h;
}

uint16_t createDialog(uint32_t hInst, const std::vector<uint8_t>& t, uint16_t owner, uint32_t dlgProc, uint32_t param) {
    return createDialog(hInst, t, owner, dlgProc, param, nullptr, nullptr);
}

int runDialog(uint16_t h, uint16_t owner) {
    Wnd* dlg = wndGet(h);
    if (!dlg) return -1;
    Wnd* top = wndGet(owner);
    while (top && (top->style & WS_CHILD)) top = wndGet(top->parent);
    uint16_t topH = top ? top->h : 0;
    bool wasEnabled = top && !(top->style & WS_DISABLED);
    if (top) top->style |= WS_DISABLED;
    uint16_t focusSave = dlg->dlgFocusSave;
    if (!dlg->dlgEnded) showWindow(dlg, 5);
    dlg = wndGet(h);
    if (dlg && focusSave && wndGet(focusSave)) setFocus(focusSave);
    int result = 0;
    for (;;) {
        dlg = wndGet(h);
        if (!dlg) break;
        if (dlg->dlgEnded) { result = dlg->dlgResult; break; }
        Msg m;
        getMessage(m, true, true, 0);
        if (m.message == WM_QUIT) {
            g_sys.quitPosted = true;
            g_sys.quitCode = (int)m.wParam;
            break;
        }
        dlg = wndGet(h);
        if (!dlg) break;
        if (!isDialogMessage(dlg, m)) { translateMessage(m); dispatchMessage(m); }
        if (!emu::cpu->fault.empty() || g_sys.quit) break;
    }
    top = wndGet(topH);
    if (top && wasEnabled) top->style &= ~WS_DISABLED;
    destroyWindow(h);
    if (top) {
        bringToTop(top);
        g_sys.active = 0;
        setActive(top->h);
        top->ncDirty = true;
    }
    return result;
}

int dialogBox(uint32_t hInst, const std::vector<uint8_t>& tmpl, uint16_t owner, uint32_t dlgProc, uint32_t param) {
    uint16_t focus = 0;
    uint16_t h = createDialog(hInst, tmpl, owner, dlgProc, param, nullptr, &focus);
    if (!h) return -1;
    return runDialog(h, owner);
}

int dialogBoxNative(const std::vector<uint8_t>& tmpl, uint16_t owner,
                    std::function<uint32_t(Wnd*, uint32_t, uint32_t, uint32_t)> fn) {
    uint16_t focus = 0;
    uint16_t h = createDialog(0, tmpl, owner, 0, 0, fn, &focus);
    if (!h) return -1;
    return runDialog(h, owner);
}

// Builds an in-memory Win32 dialog template.
struct TmplBuilder {
    std::vector<uint8_t> d;
    void w16(int v) { d.push_back((uint8_t)v); d.push_back((uint8_t)(v >> 8)); }
    void w32(uint32_t v) { w16((int)(v & 0xffff)); w16((int)(v >> 16)); }
    void sz(const std::string& s) { for (unsigned char c : s) w16(c); w16(0); }
    void align() { while (d.size() & 3) d.push_back(0); }
    void begin(uint32_t style, int x, int y, int cx, int cy, const std::string& caption) {
        w32(style | 0x40);
        w32(0);
        w16(0);
        w16(x); w16(y); w16(cx); w16(cy);
        w16(0); w16(0); sz(caption);
        w16(8);
        sz("MS Sans Serif");
    }
    void item(int x, int y, int cx, int cy, int id, uint32_t style, uint16_t cls, const std::string& text) {
        align();
        w32(style); w32(0);
        w16(x); w16(y); w16(cx); w16(cy); w16(id);
        w16(0xffff); w16(cls);
        sz(text);
        w16(0);
        d[8]++;
    }
};

int messageBox(uint16_t owner, const std::string& text, const std::string& caption, uint32_t type) {
    FontInst* f = dlgFont();
    std::vector<std::string> lines;
    {
        std::string cur;
        for (char c : text) { if (c == '\n') { lines.push_back(cur); cur.clear(); } else if (c != '\r') cur.push_back(c); }
        lines.push_back(cur);
    }
    int maxw = 0;
    for (auto& l : lines) maxw = std::max(maxw, f->textWidth(l));
    int textW = std::min(std::max(maxw, 120), 380);
    int nlines = 0;
    for (auto& l : lines) nlines += std::max(1, (f->textWidth(l) + textW - 1) / textW);
    int textH = nlines * f->height;
    int icon = (type & 0xf0) ? 1 : 0;
    int btnSet = type & 0x0f;
    struct B { const char* t; int id; };
    std::vector<B> btns;
    switch (btnSet) {
        case 1: btns = {{"OK", 1}, {"Cancel", 2}}; break;
        case 2: btns = {{"&Abort", 3}, {"&Retry", 4}, {"&Ignore", 5}}; break;
        case 3: btns = {{"&Yes", 6}, {"&No", 7}, {"Cancel", 2}}; break;
        case 4: btns = {{"&Yes", 6}, {"&No", 7}}; break;
        case 5: btns = {{"&Retry", 4}, {"Cancel", 2}}; break;
        default: btns = {{"OK", 1}}; break;
    }
    int defIdx = (type >> 8) & 3;
    int bx = 6, by = 13;
    auto ux = [&](int px) { return (px * 4 + bx - 1) / bx; };
    auto uy = [&](int px) { return (px * 8 + by - 1) / by; };
    int iconW = icon ? 32 + 12 : 0;
    int cw = ux(textW + iconW + 24);
    int bw = 50, bh = 14, gap = 6;
    int btnTotal = (int)btns.size() * bw + ((int)btns.size() - 1) * gap;
    cw = std::max(cw, btnTotal + 16);
    int ch = uy(std::max(textH, icon ? 32 : 0) + 20) + bh + 10;
    TmplBuilder b;
    b.begin(0x80000000u | 0x00c00000u | 0x80 | 0x0800 | WS_SYSMENU, 0, 0, cw, ch, caption.empty() ? "Error" : caption);
    b.item(ux(iconW) + 6, 8, ux(textW + 4), uy(textH) + 2, -1, 0x50000000u | 0x80, 0x82, text);
    int bxs = (cw - btnTotal) / 2;
    for (size_t i = 0; i < btns.size(); i++) {
        uint32_t st = 0x50010000u | ((int)i == defIdx ? 1 : 0);
        b.item(bxs + (int)i * (bw + gap), ch - bh - 6, bw, bh, btns[i].id, st, 0x80, btns[i].t);
    }
    int iconType = (type >> 4) & 7;
    return dialogBoxNative(b.d, owner, [&](Wnd* w, uint32_t msg, uint32_t wp, uint32_t) -> uint32_t {
        if (msg == WM_INITDIALOG) return 1;
        if (msg == WM_COMMAND) {
            uint32_t id = wp & 0xffff;
            for (auto& bt : btns) if (bt.id == (int)id) { endDialog(w, (int)id); return 1; }
            if (id == 2) {
                bool hasCancel = false;
                for (auto& bt : btns) if (bt.id == 2) hasCancel = true;
                if (hasCancel || btns.size() == 1) endDialog(w, btns.size() == 1 ? btns[0].id : 2);
                return 1;
            }
        }
        if (msg == WM_PAINT && icon) {
            defaultPaint(w);
            Rect r = Rect(w->cr.l + 12, w->cr.t + 10, w->cr.l + 44, w->cr.t + 42);
            Region vis = visibleRegion(w, true);
            if (vis.contains(r.l, r.t)) {
                uint8_t c = iconType == 1 ? C_RED : iconType == 3 ? C_YELLOW : C_BLUE;
                Region circ = Region::ellipse(r);
                for (auto& rr : circ.rects) fillRectScreen(rr, c);
                const char* glyph = iconType == 1 ? "X" : iconType == 2 ? "?" : iconType == 3 ? "!" : "i";
                static std::shared_ptr<FontInst> big;
                if (!big) {
                    uint8_t lf[50] = {};
                    int h = -22;
                    lf[0] = (uint8_t)h; lf[1] = 0xff;
                    lf[8] = 0xbc; lf[9] = 2;
                    strncpy((char*)&lf[18], "Arial", 31);
                    big = fontCreate(lf);
                }
                int gw = big->textWidth(glyph);
                drawTextScreen(r.l + (r.w() - gw) / 2, r.t + (r.h() - big->height) / 2, glyph, iconType == 3 ? C_BLACK : C_WHITE, big.get(), r);
            }
            return 1;
        }
        return 0;
    });
}

// ---------------------------------------------------------------------------
void registerDialogApi() {
    using emu::Call;
    auto U = [](const char* name, int argc, emu::ApiFn fn) { emu::defineApi("USER32.dll", name, argc, std::move(fn)); };
    auto findTemplate = [](uint32_t inst, uint32_t name) {
        auto t = loadResource(inst, 5, name);
        if (t.empty()) emu::log("dialog template %s not found", resName(name).c_str());
        return t;
    };
    U("DialogBoxParamA", 5, [findTemplate](Call& c) -> uint32_t {
        auto t = findTemplate(c.a(0), c.a(1));
        if (t.empty()) return 0xffffffffu;
        return (uint32_t)dialogBox(c.a(0), t, (uint16_t)c.a(2), c.a(3), c.a(4));
    });
    U("DialogBoxIndirectParamA", 5, [](Call& c) -> uint32_t {
        std::vector<uint8_t> t(8192);
        g.rdbuf(c.a(1), t.data(), t.size());
        return (uint32_t)dialogBox(c.a(0), t, (uint16_t)c.a(2), c.a(3), c.a(4));
    });
    U("CreateDialogParamA", 5, [findTemplate](Call& c) -> uint32_t {
        auto t = findTemplate(c.a(0), c.a(1));
        if (t.empty()) return 0;
        return createDialog(c.a(0), t, (uint16_t)c.a(2), c.a(3), c.a(4));
    });
    U("CreateDialogIndirectParamA", 5, [](Call& c) -> uint32_t {
        std::vector<uint8_t> t(8192);
        g.rdbuf(c.a(1), t.data(), t.size());
        return createDialog(c.a(0), t, (uint16_t)c.a(2), c.a(3), c.a(4));
    });
    U("EndDialog", 2, [](Call& c) -> uint32_t { endDialog(wndGet((uint16_t)c.a(0)), c.i(1)); return 1; });
    U("DefDlgProcA", 4, [](Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(0));
        if (!w) return 0;
        // called from an application dialog class procedure: run the dialog logic without re-calling it
        uint32_t saveProc = w->wndProc;
        (void)saveProc;
        return defDlgProc(w, c.a(1), c.a(2), c.a(3));
    });
    U("IsDialogMessageA", 2, [](Call& c) -> uint32_t {
        Wnd* d = wndGet((uint16_t)c.a(0));
        if (!d) return 0;
        uint32_t p = c.a(1);
        Msg m;
        m.hwnd = (uint16_t)g.rd(p);
        m.message = g.rd(p + 4);
        m.wParam = g.rd(p + 8);
        m.lParam = g.rd(p + 12);
        m.time = g.rd(p + 16);
        Wnd* target = wndGet(m.hwnd);
        if (!target || (target != d && !(target->style & WS_CHILD && target->parent == d->h))) return 0;
        return isDialogMessage(d, m) ? 1 : 0;
    });
    U("GetDlgItem", 2, [](Call& c) -> uint32_t { Wnd* it = dlgItem(wndGet((uint16_t)c.a(0)), c.a(1)); return it ? it->h : 0; });
    U("GetDlgCtrlID", 1, [](Call& c) -> uint32_t { Wnd* w = wndGet((uint16_t)c.a(0)); return w ? w->id : 0; });
    U("SetDlgItemTextA", 3, [](Call& c) -> uint32_t {
        Wnd* it = dlgItem(wndGet((uint16_t)c.a(0)), c.a(1));
        if (it) sendMessage(it->h, WM_SETTEXT, 0, c.a(2));
        return it ? 1 : 0;
    });
    U("GetDlgItemTextA", 4, [](Call& c) -> uint32_t {
        Wnd* it = dlgItem(wndGet((uint16_t)c.a(0)), c.a(1));
        if (!it) { if (c.a(3)) g.wb(c.a(2), 0); return 0; }
        return sendMessage(it->h, WM_GETTEXT, c.a(3), c.a(2));
    });
    U("SetDlgItemInt", 4, [](Call& c) -> uint32_t {
        Wnd* it = dlgItem(wndGet((uint16_t)c.a(0)), c.a(1));
        if (!it) return 0;
        std::string s = c.a(3) ? std::to_string((int32_t)c.a(2)) : std::to_string(c.a(2));
        size_t mark = g.scratchMark();
        uint32_t sp = g.scratchAlloc((uint32_t)s.size() + 1);
        g.wstr(sp, s, s.size() + 1);
        sendMessage(it->h, WM_SETTEXT, 0, sp);
        g.scratchRelease(mark);
        return 1;
    });
    U("GetDlgItemInt", 4, [](Call& c) -> uint32_t {
        Wnd* it = dlgItem(wndGet((uint16_t)c.a(0)), c.a(1));
        std::string t = it ? it->text : "";
        if (it && it->ctl) {
            size_t mark = g.scratchMark();
            uint32_t sp = g.scratchAlloc(64);
            sendMessage(it->h, WM_GETTEXT, 64, sp);
            t = g.str(sp);
            g.scratchRelease(mark);
        }
        char* end = nullptr;
        long v = strtol(t.c_str(), &end, 10);
        bool ok = it && end && end != t.c_str();
        if (c.a(2)) g.wd(c.a(2), ok);
        return ok ? (uint32_t)v : 0;
    });
    U("CheckRadioButton", 4, [](Call& c) -> uint32_t {
        Wnd* d = wndGet((uint16_t)c.a(0));
        for (uint32_t id = c.a(1); id <= c.a(2) && d; id++) {
            Wnd* it = dlgItem(d, id);
            if (it) sendMessage(it->h, 0xf1, id == c.a(3), 0);
            if (id == 0xffffffffu) break;
        }
        return 1;
    });
    U("CheckDlgButton", 3, [](Call& c) -> uint32_t {
        Wnd* it = dlgItem(wndGet((uint16_t)c.a(0)), c.a(1));
        if (it) sendMessage(it->h, 0xf1, c.a(2), 0);
        return 1;
    });
    U("IsDlgButtonChecked", 2, [](Call& c) -> uint32_t {
        Wnd* it = dlgItem(wndGet((uint16_t)c.a(0)), c.a(1));
        return it ? sendMessage(it->h, 0xf0, 0, 0) : 0;
    });
    U("SendDlgItemMessageA", 5, [](Call& c) -> uint32_t {
        Wnd* it = dlgItem(wndGet((uint16_t)c.a(0)), c.a(1));
        return it ? sendMessage(it->h, c.a(2), c.a(3), c.a(4)) : 0;
    });
    U("GetNextDlgTabItem", 3, [](Call& c) -> uint32_t {
        Wnd* d = wndGet((uint16_t)c.a(0));
        return d ? nextTab(d, (uint16_t)c.a(1), c.a(2) != 0) : 0;
    });
    U("MapDialogRect", 2, [](Call& c) -> uint32_t {
        Rect r = readRect(c.a(1));
        writeRect(c.a(1), Rect((r.l * 6 + 2) / 4, (r.t * 13 + 4) / 8, (r.r * 6 + 2) / 4, (r.b * 13 + 4) / 8));
        return 1;
    });
    U("GetDialogBaseUnits", 0, [](Call&) -> uint32_t { return MAKELONG(6, 13); });
    U("MessageBoxA", 4, [](Call& c) -> uint32_t {
        std::string text = g.str(c.a(1)), cap = g.str(c.a(2));
        emu::log("MessageBox '%s': %s", cap.c_str(), text.c_str());
        return (uint32_t)messageBox((uint16_t)c.a(0), text, cap, c.a(3));
    });
}

// ---------------------------------------------------------------------------
// COMDLG32: GetOpenFileNameA / GetSaveFileNameA (a simple single-folder dialog)
static bool wildMatchName(const std::string& pat, const std::string& name) {
    std::string p = upper(pat), n = upper(name);
    if (p == "*.*" || p == "*") return true;
    if (p.size() > 1 && p[0] == '*' && p[1] == '.') {
        std::string ext = p.substr(1);
        return n.size() >= ext.size() && n.compare(n.size() - ext.size(), ext.size(), ext) == 0;
    }
    return p == n;
}

static int fileDialog(uint32_t ofn, bool save) {
    uint16_t owner = (uint16_t)g.rd(ofn + 4);
    uint32_t pFilter = g.rd(ofn + 12);
    uint32_t filterIndex = g.rd(ofn + 24);
    uint32_t pFile = g.rd(ofn + 28), nMaxFile = g.rd(ofn + 32);
    uint32_t pTitleOut = g.rd(ofn + 36), nMaxTitle = g.rd(ofn + 40);
    uint32_t pInitDir = g.rd(ofn + 44), pTitle = g.rd(ofn + 48);
    uint32_t flags = g.rd(ofn + 52);
    uint32_t pDefExt = g.rd(ofn + 60);
    std::vector<std::pair<std::string, std::string>> filters;
    if (pFilter) {
        uint32_t p = pFilter;
        for (int guard = 0; guard < 16; guard++) {
            std::string d = g.str(p);
            if (d.empty()) break;
            p += (uint32_t)d.size() + 1;
            std::string pat = g.str(p);
            p += (uint32_t)pat.size() + 1;
            filters.push_back({d, pat});
        }
    }
    std::vector<std::string> patterns = {"*.*"};
    if (!filters.empty()) {
        size_t fi = filterIndex ? filterIndex - 1 : 0;
        if (fi >= filters.size()) fi = 0;
        patterns.clear();
        std::string pl = filters[fi].second;
        size_t s0 = 0;
        while (s0 <= pl.size()) {
            size_t sc = pl.find(';', s0);
            patterns.push_back(pl.substr(s0, sc == std::string::npos ? std::string::npos : sc - s0));
            if (sc == std::string::npos) break;
            s0 = sc + 1;
        }
    }
    std::string dir = pInitDir ? g.str(pInitDir) : "";
    if (dir.empty()) dir = dos::g_vfs.cwd();
    dir = dos::g_vfs.absolute(dir);
    std::string initial = pFile ? g.str(pFile) : "";
    {
        size_t bs = initial.find_last_of("\\:");
        if (bs != std::string::npos) {
            std::string d = initial.substr(0, initial.find_last_of('\\') == std::string::npos ? bs + 1 : initial.find_last_of('\\'));
            if (dos::g_vfs.isDir(d)) dir = dos::g_vfs.absolute(d);
            initial = initial.substr(bs + 1);
        }
    }
    if (initial.find('*') != std::string::npos) initial.clear();
    std::string title = pTitle ? g.str(pTitle) : (save ? "Save As" : "Open");

    TmplBuilder b;
    b.begin(0x80000000u | 0x00c00000u | 0x80 | 0x0800 | WS_SYSMENU, 0, 0, 220, 136, title);
    b.item(6, 6, 120, 9, -1, 0x50000000u, 0x82, "File &name:");
    b.item(6, 16, 120, 12, 100, 0x50810080u, 0x81, initial);
    b.item(6, 32, 120, 82, 101, 0x50a10001u | 0x2, 0x83, "");
    b.item(6, 120, 208, 9, 102, 0x50000000u | 0x80, 0x82, "Folder: " + dir);
    b.item(140, 16, 70, 14, 1, 0x50010001u, 0x80, save ? "&Save" : "&Open");
    b.item(140, 34, 70, 14, 2, 0x50010000u, 0x80, "Cancel");
    std::string chosen;
    int r = dialogBoxNative(b.d, owner, [&](Wnd* w, uint32_t msg, uint32_t wp, uint32_t) -> uint32_t {
        if (msg == WM_INITDIALOG) {
            Wnd* lb = dlgItem(w, 101);
            if (lb) {
                for (auto& n : dos::g_vfs.list(dir)) {
                    if (dos::g_vfs.isDir(dir + "\\" + n)) continue;
                    bool ok = false;
                    for (auto& p : patterns) ok = ok || wildMatchName(p, n);
                    if (!ok) continue;
                    std::string lower = n;
                    for (auto& c : lower) c = (char)tolower((unsigned char)c);
                    size_t mark = g.scratchMark();
                    uint32_t s = g.scratchAlloc((uint32_t)lower.size() + 1);
                    g.wstr(s, lower, lower.size() + 1);
                    sendMessage(lb->h, 0x180, 0, s);
                    g.scratchRelease(mark);
                }
            }
            Wnd* ed = dlgItem(w, 100);
            if (ed) setFocus(ed->h);
            return 0;
        }
        if (msg == WM_COMMAND) {
            uint32_t id = wp & 0xffff, code = wp >> 16;
            if (id == 101) {
                Wnd* lb = dlgItem(w, 101);
                if (lb && (code == 1 || code == 2)) {
                    int sel = (int32_t)sendMessage(lb->h, 0x188, 0, 0);
                    if (sel >= 0) {
                        size_t mark = g.scratchMark();
                        uint32_t s = g.scratchAlloc(260);
                        sendMessage(lb->h, 0x189, (uint32_t)sel, s);
                        Wnd* ed = dlgItem(w, 100);
                        if (ed) sendMessage(ed->h, WM_SETTEXT, 0, s);
                        g.scratchRelease(mark);
                        if (code == 2) postMessage(w->h, WM_COMMAND, MAKELONG(1, 0), 0);
                    }
                }
                return 1;
            }
            if (id == 1) {
                Wnd* ed = dlgItem(w, 100);
                std::string name;
                if (ed) {
                    size_t mark = g.scratchMark();
                    uint32_t s = g.scratchAlloc(260);
                    sendMessage(ed->h, WM_GETTEXT, 260, s);
                    name = g.str(s);
                    g.scratchRelease(mark);
                }
                while (!name.empty() && name.back() == ' ') name.pop_back();
                while (!name.empty() && name.front() == ' ') name.erase(0, 1);
                if (name.empty()) return 1;
                if (name.find('\\') != std::string::npos || name.find(':') != std::string::npos) {
                    size_t bs = name.find_last_of("\\:");
                    name = name.substr(bs + 1);
                }
                if (name.find_first_of("/<>|\"?*") != std::string::npos) {
                    messageBox(w->h, "A file name cannot contain any of these characters:\n/ < > | \" ? *", title, 0x30);
                    return 1;
                }
                if (name.find('.') == std::string::npos && pDefExt) name += "." + g.str(pDefExt);
                std::string full = dir + (dir.back() == '\\' ? "" : "\\") + name;
                bool exists = dos::g_vfs.exists(full);
                if (!save && (flags & 0x1000) && !exists) {
                    messageBox(w->h, name + "\nFile not found.\nPlease verify the correct file name was given.", title, 0x30);
                    return 1;
                }
                if (save && exists && (flags & 2)) {
                    if (messageBox(w->h, name + " already exists.\nDo you want to replace it?", title, 0x34) != 6) return 1;
                }
                chosen = full;
                endDialog(w, 1);
                return 1;
            }
            if (id == 2) { endDialog(w, 0); return 1; }
        }
        return 0;
    });
    if (r != 1 || chosen.empty()) return 0;
    if (pFile) g.wstr(pFile, chosen, nMaxFile);
    size_t off = chosen.rfind('\\') + 1;
    std::string t = chosen.substr(off);
    if (pTitleOut) g.wstr(pTitleOut, t, nMaxTitle);
    g.ww(ofn + 56, (uint16_t)off);
    size_t dot = chosen.rfind('.');
    g.ww(ofn + 58, (uint16_t)(dot != std::string::npos && dot > off ? dot + 1 : chosen.size()));
    return 1;
}

void registerComdlg32() {
    emu::defineApi("COMDLG32.dll", "GetOpenFileNameA", 1, [](emu::Call& c) -> uint32_t { return (uint32_t)fileDialog(c.a(0), false); });
    emu::defineApi("COMDLG32.dll", "GetSaveFileNameA", 1, [](emu::Call& c) -> uint32_t { return (uint32_t)fileDialog(c.a(0), true); });
    emu::defineApi("COMDLG32.dll", "CommDlgExtendedError", 0, [](emu::Call&) -> uint32_t { return 0; });
}

}  // namespace ui

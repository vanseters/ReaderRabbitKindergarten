// USER: windows, messages, painting, input, timers.
#include <algorithm>
#include <cstring>

#include "host.h"
#include "vfs.h"
#include "host.h"
#include "ui.h"

namespace ui {

uint32_t g_cbtHook = 0;  // guest WH_CBT hook procedure (SetWindowsHookExA)


uint32_t nativeControlProc(Wnd* w, uint32_t msg, uint32_t wp, uint32_t lp);
uint32_t sysColor(int i);

// Native window procedures are reachable from the guest through API thunks.
static std::map<uint32_t, std::unique_ptr<NativeWndProc>> g_nativeWndProcs;
uint32_t makeNativeWndProc(NativeWndProc fn) {
    auto holder = std::make_unique<NativeWndProc>(std::move(fn));
    NativeWndProc* fp = holder.get();
    uint32_t a = emu::defineThunk("native wndproc", 4, [fp](emu::Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(0));
        return w ? (*fp)(w, c.a(1), c.a(2), c.a(3)) : 0;
    });
    g_nativeWndProcs[a] = std::move(holder);
    return a;
}
NativeWndProc* nativeWndProc(uint32_t addr) {
    auto it = g_nativeWndProcs.find(addr);
    return it == g_nativeWndProcs.end() ? nullptr : it->second.get();
}

uint32_t nowMs() { return (uint32_t)(host::ticks() - g_sys.startMs); }

Wnd* wndGet(uint16_t h) {
    auto it = g_sys.wnds.find(h);
    return (it == g_sys.wnds.end() || it->second->destroyed) ? nullptr : it->second.get();
}

bool isVisible(Wnd* w) {
    while (w) {
        if (!(w->style & WS_VISIBLE)) return false;
        if (!(w->style & WS_CHILD)) return true;
        w = wndGet(w->parent);
    }
    return false;
}

bool isEnabledDeep(Wnd* w) {
    while (w) {
        if (w->style & WS_DISABLED) return false;
        if (!(w->style & WS_CHILD)) return true;
        w = wndGet(w->parent);
    }
    return true;
}

Wnd* topLevel(Wnd* w) {
    while (w && (w->style & WS_CHILD)) w = wndGet(w->parent);
    return w;
}

// ---------------------------------------------------------------------------
// messages
uint32_t callWndProc(uint32_t proc, uint16_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp) {
    if (NativeWndProc* np = nativeWndProc(proc)) {
        Wnd* w = wndGet(hwnd);
        return w ? (*np)(w, msg, wp, lp) : 0;
    }
    if (!proc) return 0;
    if (emu::g_trace && msg != WM_MOUSEMOVE && msg != WM_SETCURSOR && msg != WM_NCHITTEST)
        emu::log("  SendMessage %04X msg %04X wp %08X lp %08X", hwnd, msg, wp, lp);
    if (!emu::cpu->fault.empty()) return 0;
    return emu::cpu->call(proc, {hwnd, msg, wp, lp});
}

uint32_t sendMessage(uint16_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp) {
    Wnd* w = wndGet(hwnd);
    if (!w) return 0;
    return callWndProc(w->wndProc, hwnd, msg, wp, lp);
}

void postMessage(uint16_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp) {
    Msg m;
    m.hwnd = hwnd;
    m.message = msg;
    m.wParam = wp;
    m.lParam = lp;
    m.time = nowMs();
    m.x = g_sys.mouseX;
    m.y = g_sys.mouseY;
    g_sys.queue.push_back(m);
}

// ---------------------------------------------------------------------------
// geometry and non-client layout
struct NcLayout {
    int border = 0, caption = 0, menu = 0, vscroll = 0, hscroll = 0, edge = 0;
};

static bool isDlgFrame(Wnd* w) {
    return (w->exStyle & WS_EX_DLGMODALFRAME) || (w->isDialog && (w->style & 0x80)) ||
           ((w->style & WS_DLGFRAME) && !(w->style & WS_BORDER));
}

// Windows 95 metrics: sizing frame 4, dialog frame 3, border 1, caption 18 + 1, menu bar 19, scroll bars 16.
static NcLayout ncLayout(Wnd* w) {
    NcLayout n;
    if (w->style & WS_THICKFRAME) n.border = 4;
    else if (isDlgFrame(w)) n.border = 3;
    else if (w->style & WS_BORDER) n.border = 1;
    if ((w->style & WS_CAPTION) == WS_CAPTION) n.caption = 19;
    if (w->hmenu && !(w->style & WS_CHILD)) n.menu = menuBarHeight(w);
    if (w->exStyle & WS_EX_CLIENTEDGE) n.edge = 2;
    else if (w->exStyle & WS_EX_STATICEDGE) n.edge = 1;
    if (w->style & WS_VSCROLL) n.vscroll = 16;
    if (w->style & WS_HSCROLL) n.hscroll = 16;
    return n;
}

void recalcClient(Wnd* w) {
    NcLayout n = ncLayout(w);
    int e = n.edge;
    w->cr = Rect(w->wr.l + n.border + e, w->wr.t + n.border + n.caption + n.menu + e, w->wr.r - n.border - e - n.vscroll,
                 w->wr.b - n.border - e - n.hscroll);
    if (w->cr.r < w->cr.l) w->cr.r = w->cr.l;
    if (w->cr.b < w->cr.t) w->cr.b = w->cr.t;
}

Rect captionRect(Wnd* w) {
    NcLayout n = ncLayout(w);
    return Rect(w->wr.l + n.border, w->wr.t + n.border, w->wr.r - n.border, w->wr.t + n.border + n.caption - 1);
}

Rect menuBarRect(Wnd* w) {
    NcLayout n = ncLayout(w);
    int top = w->wr.t + n.border + n.caption;
    return Rect(w->wr.l + n.border, top, w->wr.r - n.border, top + n.menu);
}

static Rect vscrollRect(Wnd* w) {
    NcLayout n = ncLayout(w);
    if (!n.vscroll) return Rect();
    return Rect(w->cr.r, w->cr.t, w->cr.r + n.vscroll, w->cr.b);
}

static Rect hscrollRect(Wnd* w) {
    NcLayout n = ncLayout(w);
    if (!n.hscroll) return Rect();
    return Rect(w->cr.l, w->cr.b, w->cr.r, w->cr.b + n.hscroll);
}

// caption buttons: close, maximize, minimize (right to left)
static Rect closeButtonRect(Wnd* w) {
    Rect cr = captionRect(w);
    return Rect(cr.r - 18, cr.t + 2, cr.r - 2, cr.t + 16);
}

// ---------------------------------------------------------------------------
// painting helpers (Windows 95 3-D look)
void drawEdgeScreen(const Rect& r, bool raised, bool outerOnly = false) {
    uint8_t tlo = raised ? C_LTGRAY : C_DKGRAY, bro = raised ? C_BLACK : C_WHITE;
    uint8_t tli = raised ? C_WHITE : C_BLACK, bri = raised ? C_DKGRAY : C_LTGRAY;
    fillRectScreen(Rect(r.l, r.t, r.r - 1, r.t + 1), tlo);
    fillRectScreen(Rect(r.l, r.t, r.l + 1, r.b - 1), tlo);
    fillRectScreen(Rect(r.l, r.b - 1, r.r, r.b), bro);
    fillRectScreen(Rect(r.r - 1, r.t, r.r, r.b), bro);
    if (outerOnly) return;
    Rect i = r.inflate(-1);
    fillRectScreen(Rect(i.l, i.t, i.r - 1, i.t + 1), tli);
    fillRectScreen(Rect(i.l, i.t, i.l + 1, i.b - 1), tli);
    fillRectScreen(Rect(i.l, i.b - 1, i.r, i.b), bri);
    fillRectScreen(Rect(i.r - 1, i.t, i.r, i.b), bri);
}

static void draw3dBox(const Rect& r, bool pressed) {
    fillRectScreen(r, C_LTGRAY);
    if (pressed) {
        frameRectScreen(r, C_DKGRAY);
    } else {
        drawEdgeScreen(r, true);
    }
}

static void drawArrow(const Rect& r, int dir, uint8_t c) {
    int cx = (r.l + r.r) / 2, cy = (r.t + r.b) / 2;
    for (int i = 0; i < 4; i++) {
        switch (dir) {
            case 0: fillRectScreen(Rect(cx - i, cy - 2 + i, cx + i + 1, cy - 1 + i), c); break;  // up
            case 1: fillRectScreen(Rect(cx - 3 + i, cy - 1 + i, cx + 4 - i, cy + i), c); break;  // down
            case 2: fillRectScreen(Rect(cx - 2 + i, cy - i, cx - 1 + i, cy + i + 1), c); break;  // left
            case 3: fillRectScreen(Rect(cx + 1 - i, cy - 3 + i, cx + 2 - i, cy + 4 - i), c); break;  // right
        }
    }
}

void drawScrollBar(const Rect& r, bool vert, const ScrollInfo& si, bool enabled) {
    if (r.empty()) return;
    // Windows 95 trough: a white/light-gray checkerboard
    for (int y = r.t; y < r.b; y++)
        for (int x = r.l; x < r.r; x++) g_sys.screen[y * Sys::W + x] = indexToScreenPixel(((x + y) & 1) ? C_WHITE : C_LTGRAY);
    int sz = vert ? r.w() : r.h();
    Rect a1 = vert ? Rect(r.l, r.t, r.r, r.t + sz) : Rect(r.l, r.t, r.l + sz, r.b);
    Rect a2 = vert ? Rect(r.l, r.b - sz, r.r, r.b) : Rect(r.r - sz, r.t, r.r, r.b);
    draw3dBox(a1, false);
    draw3dBox(a2, false);
    drawArrow(a1, vert ? 0 : 2, enabled ? C_BLACK : C_DKGRAY);
    drawArrow(a2, vert ? 1 : 3, enabled ? C_BLACK : C_DKGRAY);
    int range = si.max - si.min;
    if (range > 0 && enabled) {
        int track = (vert ? r.h() : r.w()) - 2 * sz;
        int pos = sz + (int)((int64_t)(si.pos - si.min) * (track - sz) / range);
        Rect th = vert ? Rect(r.l, r.t + pos, r.r, r.t + pos + sz) : Rect(r.l + pos, r.t, r.l + pos + sz, r.b);
        draw3dBox(th, false);
    }
}

static void drawCaptionButton(const Rect& b, int kind, bool enabled) {
    draw3dBox(b, false);
    uint8_t c = enabled ? C_BLACK : C_DKGRAY;
    int cx = (b.l + b.r) / 2, cy = (b.t + b.b) / 2;
    if (kind == 0) {  // close: an X
        for (int i = 0; i < 6; i++) {
            fillRectScreen(Rect(cx - 4 + i, cy - 3 + i, cx - 2 + i, cy - 2 + i), c);
            fillRectScreen(Rect(cx + 2 - i, cy - 3 + i, cx + 4 - i, cy - 2 + i), c);
        }
    } else if (kind == 1) {  // maximize: a window
        frameRectScreen(Rect(cx - 5, cy - 4, cx + 4, cy + 4), c);
        fillRectScreen(Rect(cx - 5, cy - 3, cx + 4, cy - 2), c);
    } else {  // minimize: a bar
        fillRectScreen(Rect(cx - 4, cy + 2, cx + 2, cy + 4), c);
    }
}

void paintNC(Wnd* w) {
    if (!isVisible(w)) return;
    w->ncDirty = false;
    NcLayout n = ncLayout(w);
    Region vis = visibleRegion(w, false).subtract(w->cr);
    if (vis.empty()) return;
    // We draw to the screen directly but must respect visibility; render into a temporary copy and mask.
    std::vector<uint32_t> save = g_sys.screen;
    Rect wr = w->wr;
    bool active = topLevel(w) && topLevel(w)->h == g_sys.active;
    if (n.border >= 3) {
        fillRectScreen(wr, C_LTGRAY);
        drawEdgeScreen(wr, true);
    } else if (n.border == 1) {
        frameRectScreen(wr, (w->style & WS_CHILD) ? C_BLACK : C_DKGRAY);
    }
    if (n.caption) {
        Rect cr = captionRect(w);
        fillRectScreen(cr, active ? C_DKBLUE : C_DKGRAY);
        fillRectScreen(Rect(cr.l, cr.b, cr.r, cr.b + 1), C_LTGRAY);
        Rect textR = Rect(cr.l + 4, cr.t, cr.r, cr.b);
        int right = cr.r - 2;
        if (w->style & WS_SYSMENU) {
            Rect b = closeButtonRect(w);
            drawCaptionButton(b, 0, true);
            right = b.l - 2;
            if (!(w->style & WS_CHILD) && !w->isDialog && (w->style & (WS_MAXIMIZEBOX | WS_MINIMIZEBOX))) {
                Rect mb(right - 16, b.t, right, b.b);
                drawCaptionButton(mb, 1, (w->style & WS_MAXIMIZEBOX) != 0);
                Rect nb(mb.l - 16, b.t, mb.l, b.b);
                drawCaptionButton(nb, 2, (w->style & WS_MINIMIZEBOX) != 0);
                right = nb.l - 2;
            }
        }
        textR.r = right;
        static std::shared_ptr<FontInst> capFont;
        if (!capFont) {
            uint8_t lf[50] = {};
            int h = -11;
            lf[0] = (uint8_t)h; lf[1] = 0xff;
            lf[8] = 0xbc; lf[9] = 2;  // 700
            strncpy((char*)&lf[18], "MS Sans Serif", 31);
            capFont = fontCreate(lf);
        }
        FontInst* f = capFont.get();
        drawTextScreen(textR.l, cr.t + (cr.h() - f->height) / 2, w->text, active ? C_WHITE : C_LTGRAY, f, textR);
    }
    if (n.menu) menuDrawBar(w);
    if (n.edge) {
        Rect er(w->cr.l - n.edge, w->cr.t - n.edge, w->cr.r + n.vscroll + n.edge, w->cr.b + n.hscroll + n.edge);
        drawEdgeScreen(er, false, n.edge == 1);
    }
    if (n.vscroll) {
        bool en = w->vscroll.max > w->vscroll.min;
        drawScrollBar(vscrollRect(w), true, w->vscroll, en);
    }
    if (n.hscroll) drawScrollBar(hscrollRect(w), false, w->hscroll, w->hscroll.max > w->hscroll.min);
    if (n.vscroll && n.hscroll) fillRectScreen(Rect(w->cr.r, w->cr.b, w->cr.r + 16, w->cr.b + 16), C_LTGRAY);
    // restore pixels outside the visible non-client region
    Region keep = Region(Rect(0, 0, Sys::W, Sys::H)).subtract(vis);
    for (auto& r : keep.rects)
        for (int y = r.t; y < r.b; y++) memcpy(&g_sys.screen[y * Sys::W + r.l], &save[y * Sys::W + r.l], r.w() * 4);
}

void redrawAll() {
    fillRectScreen(Rect(0, 0, Sys::W, Sys::H), C_BLACK);
    for (auto& kv : g_sys.wnds) {
        Wnd* w = kv.second.get();
        if (w->destroyed || !isVisible(w)) continue;
        w->ncDirty = true;
        invalidate(w, nullptr, true);
    }
}

// ---------------------------------------------------------------------------
// invalidation
void invalidate(Wnd* w, const Rect* rc, bool erase) {
    if (!w) return;
    Rect cl(0, 0, w->cr.w(), w->cr.h());
    Rect r = rc ? rc->inter(cl) : cl;
    if (r.empty()) return;
    w->invalid.addRect(r);
    if (w->invalid.rects.size() > 32) w->invalid = Region(w->invalid.bounds());
    if (erase) w->erase = true;
}

void invalidateTree(Wnd* w, const Rect& scr) {
    if (!w || !isVisible(w)) return;
    if (!scr.inter(w->wr).empty()) {
        Rect c = scr.inter(w->cr);
        if (!c.empty()) {
            Rect cc = c.offset(-w->cr.l, -w->cr.t);
            invalidate(w, &cc, true);
        }
        Region nc = Region(w->wr).subtract(w->cr);
        if (!nc.intersect(scr).empty()) w->ncDirty = true;
    }
    for (uint16_t ch : w->children) invalidateTree(wndGet(ch), scr);
}

void invalidateScreenRect(const Rect& scr) {
    Wnd* desk = wndGet(g_sys.desktop);
    if (!desk) return;
    // desktop background for uncovered areas
    Region uncovered(scr.inter(Rect(0, 0, Sys::W, Sys::H)));
    for (uint16_t h : desk->children) {
        Wnd* w = wndGet(h);
        if (w && isVisible(w)) uncovered = uncovered.subtract(w->wr);
    }
    for (auto& r : uncovered.rects) fillRectScreen(r, C_BLACK);
    for (uint16_t h : desk->children) invalidateTree(wndGet(h), scr);
}

// ---------------------------------------------------------------------------
// window creation / destruction
static WndClass* findClass(const std::string& name) {
    auto it = g_sys.classes.find(upper(name));
    return it == g_sys.classes.end() ? nullptr : it->second.get();
}

void bringToTop(Wnd* w) {
    Wnd* p = wndGet(w->parent);
    if (!p) return;
    auto& v = p->children;
    auto it = std::find(v.begin(), v.end(), w->h);
    if (it == v.begin() || it == v.end()) return;
    v.erase(it);
    // owned popups stay above their owner: insert at front
    v.insert(v.begin(), w->h);
    if (isVisible(w)) {
        invalidateTree(w, w->wr);
        w->ncDirty = true;
    }
}

void setActive(uint16_t h) {
    if (g_sys.active == h) return;
    uint16_t old = g_sys.active;
    g_sys.active = h;
    if (Wnd* ow = wndGet(old)) {
        sendMessage(old, WM_NCACTIVATE, 0, 0);
        sendMessage(old, WM_ACTIVATE, 0, h);
        if ((ow = wndGet(old))) ow->ncDirty = true;
    }
    if (wndGet(h)) {
        if (!wndGet(old)) sendMessage(h, WM_ACTIVATEAPP, 1, 0);
        sendMessage(h, WM_QUERYNEWPALETTE, 0, 0);
        sendMessage(h, WM_NCACTIVATE, 1, 0);
        sendMessage(h, WM_ACTIVATE, 1, old);
        if (Wnd* nw = wndGet(h)) nw->ncDirty = true;
    }
}

uint16_t createWindow(uint32_t exStyle, const std::string& clsName, const std::string& title, uint32_t style, int x,
                      int y, int cx, int cy, uint16_t parent, uint32_t menuOrId, uint32_t hInst, uint32_t param) {
    WndClass* cls = findClass(clsName);
    if (!cls) {
        emu::log("CreateWindow: unknown class '%s'", clsName.c_str());
        return 0;
    }
    auto wp = std::make_unique<Wnd>();
    Wnd* w = wp.get();
    w->h = g_sys.nextWnd;
    g_sys.nextWnd += 4;
    w->cls = cls;
    w->style = style;
    w->exStyle = exStyle;
    w->text = title;
    w->wndProc = cls->wndProc;
    w->hInstance = hInst;
    w->extra.assign(cls->wndExtra, 0);
    bool child = style & WS_CHILD;
    Wnd* par = wndGet(parent);
    if (child && !par) { emu::log("CreateWindow: child without parent"); return 0; }
    if (child) { w->parent = parent; w->id = menuOrId; }
    else {
        w->parent = g_sys.desktop;
        w->owner = parent;
        if (!(style & WS_POPUP)) w->style |= WS_CLIPSIBLINGS | WS_CAPTION;
        w->hmenu = (uint16_t)menuOrId;
        if (!w->hmenu && !cls->menuName.empty()) {
            uint32_t name = cls->menuName[0] == '#' ? (uint32_t)std::stoul(cls->menuName.substr(1)) : 0;
            std::vector<uint8_t> res;
            if (name) res = loadResource(cls->hInstance, 4, name);
            else {
                size_t mark = g.scratchMark();
                uint32_t sp = g.scratchAlloc((uint32_t)cls->menuName.size() + 1);
                g.wstr(sp, cls->menuName, cls->menuName.size() + 1);
                res = loadResource(cls->hInstance, 4, sp);
                g.scratchRelease(mark);
            }
            if (!res.empty()) w->hmenu = menuLoad(res);
        }
    }
    const int CWD = (int32_t)0x80000000u;
    if (!child) {
        if (x == CWD) { x = 0; y = 0; }
        if (cx == CWD) { cx = Sys::W; cy = Sys::H; }
    } else {
        if (x == CWD) x = y = 0;
        if (cx == CWD) cx = cy = 0;
    }
    int ox = child ? par->cr.l : 0, oy = child ? par->cr.t : 0;
    w->wr = Rect(ox + x, oy + y, ox + x + cx, oy + y + cy);
    recalcClient(w);
    g_sys.wnds[w->h] = std::move(wp);
    // Windows puts new child windows at the bottom of the z-order (so creation order = tab order)
    // and new top-level windows at the top.
    Wnd* pw = wndGet(w->parent);
    if (pw) {
        if (child) pw->children.push_back(w->h);
        else pw->children.insert(pw->children.begin(), w->h);
    }
    if (cls->builtin) nativeControlProc(w, UIM_ALLOC, 0, 0);  // allocate control state

    // CREATESTRUCTA
    size_t mark = g.scratchMark();
    uint32_t sName = g.scratchAlloc((uint32_t)title.size() + 1);
    g.wstr(sName, title, title.size() + 1);
    uint32_t sCls = g.scratchAlloc((uint32_t)clsName.size() + 1);
    g.wstr(sCls, clsName, clsName.size() + 1);
    uint32_t cs = g.scratchAlloc(48);
    g.wd(cs, param);
    g.wd(cs + 4, hInst);
    g.wd(cs + 8, child ? menuOrId : w->hmenu);
    g.wd(cs + 12, parent);
    g.wd(cs + 16, (uint32_t)cy);
    g.wd(cs + 20, (uint32_t)cx);
    g.wd(cs + 24, (uint32_t)y);
    g.wd(cs + 28, (uint32_t)x);
    g.wd(cs + 32, style);
    g.wd(cs + 36, sName);
    g.wd(cs + 40, sCls);
    g.wd(cs + 44, exStyle);
    uint16_t h = w->h;
    if (g_cbtHook) {  // WH_CBT HCBT_CREATEWND (MFC subclasses its windows from here)
        uint32_t cbt = g.scratchAlloc(8);
        g.wd(cbt, cs);
        g.wd(cbt + 4, 0);
        g.call(g_cbtHook, {3, h, cbt});
        if (!wndGet(h)) { g.scratchRelease(mark); return 0; }
    }
    if (!sendMessage(h, WM_NCCREATE, 0, cs)) {
        emu::log("WM_NCCREATE failed for %s", clsName.c_str());
    }
    uint32_t r = sendMessage(h, WM_CREATE, 0, cs);
    g.scratchRelease(mark);
    if ((int32_t)r == -1) { destroyWindow(h); return 0; }
    w = wndGet(h);
    if (!w) return 0;
    sendMessage(h, WM_SIZE, 0, ((uint32_t)w->cr.h() << 16) | (uint16_t)w->cr.w());
    sendMessage(h, WM_MOVE, 0, ((uint32_t)(uint16_t)(w->cr.t - oy) << 16) | (uint16_t)(w->cr.l - ox));
    if (child && par && !(exStyle & 4)) sendMessage(parent, WM_PARENTNOTIFY, MAKELONG(WM_CREATE, menuOrId), h);
    w = wndGet(h);
    if (w && (w->style & WS_VISIBLE)) {
        w->style &= ~WS_VISIBLE;
        showWindow(w, (style & WS_MAXIMIZE) ? 3 : 5);
    }
    return h;
}

void destroyWindow(uint16_t h) {
    Wnd* w = wndGet(h);
    if (!w) return;
    bool wasVisible = isVisible(w);
    Rect wr = w->wr;
    if (wasVisible && !(w->style & WS_CHILD)) w->style &= ~WS_VISIBLE;
    // destroy owned popups first
    std::vector<uint16_t> owned;
    for (auto& kv : g_sys.wnds) if (!kv.second->destroyed && kv.second->owner == h) owned.push_back(kv.first);
    for (uint16_t o : owned) destroyWindow(o);
    sendMessage(h, WM_DESTROY, 0, 0);
    w = wndGet(h);
    if (!w) return;
    std::vector<uint16_t> kids = w->children;
    for (uint16_t c : kids) destroyWindow(c);
    sendMessage(h, WM_NCDESTROY, 0, 0);
    w = wndGet(h);
    if (!w) return;
    w->destroyed = true;
    w->style &= ~WS_VISIBLE;
    if (Wnd* p = wndGet(w->parent)) {
        auto& v = p->children;
        v.erase(std::remove(v.begin(), v.end(), h), v.end());
    }
    g_sys.timers.erase(std::remove_if(g_sys.timers.begin(), g_sys.timers.end(), [h](const Timer& t) { return t.hwnd == h; }),
                       g_sys.timers.end());
    if (g_sys.focus == h) g_sys.focus = 0;
    if (g_sys.capture == h) g_sys.capture = 0;
    if (g_sys.active == h) {
        g_sys.active = 0;
        // activate owner or next top-level
        Wnd* desk = wndGet(g_sys.desktop);
        uint16_t next = w->owner;
        if (!wndGet(next) && desk) for (uint16_t c : desk->children) { Wnd* cw = wndGet(c); if (cw && isVisible(cw)) { next = c; break; } }
        if (wndGet(next)) setActive(next);
    }
    if (wasVisible) invalidateScreenRect(wr);
    // keep the object around briefly (handles may still be referenced); erase lazily
}

void showWindow(Wnd* w, int cmd) {
    bool show = cmd != 0;
    bool was = (w->style & WS_VISIBLE) != 0;
    if (cmd == 3 && !(w->style & WS_CHILD)) {  // maximize
        w->style |= WS_MAXIMIZE;
        NcLayout n = ncLayout(w);
        moveWindow(w, -n.border, -n.border, Sys::W + 2 * n.border, Sys::H + 2 * n.border, false);
    }
    if (show == was) return;
    sendMessage(w->h, WM_SHOWWINDOW, show, 0);
    if (show) {
        w->style |= WS_VISIBLE;
        if (!(w->style & WS_CHILD)) bringToTop(w);
        w->ncDirty = true;
        invalidateTree(w, w->wr);
        if (!(w->style & WS_CHILD) && cmd != 4 && cmd != 8 && !(w->style & WS_DISABLED)) setActive(w->h);
    } else {
        w->style &= ~WS_VISIBLE;
        invalidateScreenRect(w->wr);
        if (g_sys.active == w->h) {
            Wnd* desk = wndGet(g_sys.desktop);
            uint16_t next = w->owner;
            if (!wndGet(next) && desk)
                for (uint16_t c : desk->children) { Wnd* cw = wndGet(c); if (cw && isVisible(cw)) { next = c; break; } }
            g_sys.active = 0;
            if (wndGet(next)) setActive(next);
        }
        if (g_sys.focus == w->h) g_sys.focus = 0;
    }
}

static void offsetTree(Wnd* w, int dx, int dy) {
    for (uint16_t c : w->children) {
        Wnd* cw = wndGet(c);
        if (!cw) continue;
        cw->wr = cw->wr.offset(dx, dy);
        cw->cr = cw->cr.offset(dx, dy);
        offsetTree(cw, dx, dy);
    }
}

void moveWindow(Wnd* w, int x, int y, int cx, int cy, bool repaint) {
    Wnd* p = (w->style & WS_CHILD) ? wndGet(w->parent) : nullptr;
    int ox = p ? p->cr.l : 0, oy = p ? p->cr.t : 0;
    Rect old = w->wr;
    Rect nr(ox + x, oy + y, ox + x + cx, oy + y + cy);
    bool sized = nr.w() != old.w() || nr.h() != old.h();
    bool moved = nr.l != old.l || nr.t != old.t;
    if (!sized && !moved) return;
    Rect oldCr = w->cr;
    w->wr = nr;
    recalcClient(w);
    offsetTree(w, w->cr.l - oldCr.l, w->cr.t - oldCr.t);
    if (isVisible(w)) {
        invalidateScreenRect(old);
        w->ncDirty = true;
        invalidateTree(w, w->wr);
    }
    (void)repaint;
    if (moved) sendMessage(w->h, WM_MOVE, 0, ((uint32_t)(uint16_t)(w->cr.t - oy) << 16) | (uint16_t)(w->cr.l - ox));
    if (sized) sendMessage(w->h, WM_SIZE, 0, ((uint32_t)w->cr.h() << 16) | (uint16_t)w->cr.w());
}

void setFocus(uint16_t h) {
    if (g_sys.focus == h) return;
    uint16_t old = g_sys.focus;
    g_sys.focus = h;
    if (wndGet(old)) sendMessage(old, WM_KILLFOCUS, h, 0);
    if (wndGet(h) && g_sys.focus == h) sendMessage(h, WM_SETFOCUS, old, 0);
}

// ---------------------------------------------------------------------------
// hit testing
static int ncHitTest(Wnd* w, int x, int y) {
    if (!w->wr.contains(x, y)) return 0;
    if (w->cr.contains(x, y)) return 1;  // HTCLIENT
    NcLayout n = ncLayout(w);
    if (n.caption && captionRect(w).contains(x, y)) {
        if ((w->style & WS_SYSMENU) && closeButtonRect(w).contains(x, y)) return 20;  // HTCLOSE
        return 2;                                                                      // HTCAPTION
    }
    if (n.menu && menuBarRect(w).contains(x, y)) return 5;  // HTMENU
    if (n.vscroll && vscrollRect(w).contains(x, y)) return 7;
    if (n.hscroll && hscrollRect(w).contains(x, y)) return 6;
    return 18;  // HTBORDER
}

static uint16_t childFromPoint(Wnd* w, int x, int y, int* hit) {
    for (uint16_t c : w->children) {
        Wnd* cw = wndGet(c);
        if (!cw || !isVisible(cw) || !cw->wr.contains(x, y)) continue;
        if (cw->cr.contains(x, y)) {
            uint16_t deeper = childFromPoint(cw, x, y, hit);
            if (deeper) return deeper;
        }
        // static controls and group boxes are transparent to hit testing (HTTRANSPARENT)
        if (cw->cls && upper(cw->cls->name) == "STATIC") continue;
        if (cw->cls && upper(cw->cls->name) == "BUTTON" && (cw->style & 0x0f) == 7) continue;
        *hit = ncHitTest(cw, x, y);
        return c;
    }
    return 0;
}

uint16_t windowFromPoint(int x, int y, int* hit) {
    Wnd* desk = wndGet(g_sys.desktop);
    if (!desk) return 0;
    for (uint16_t h : desk->children) {
        Wnd* w = wndGet(h);
        if (!w || !isVisible(w) || !w->wr.contains(x, y)) continue;
        if (w->cr.contains(x, y)) {
            uint16_t c = childFromPoint(w, x, y, hit);
            if (c) return c;
        }
        *hit = ncHitTest(w, x, y);
        return h;
    }
    *hit = 0;
    return 0;
}

// ---------------------------------------------------------------------------
// DefWindowProc
void scrollBarClick(Wnd* w, bool vert, int x, int y);

// BeginPaint/EndPaint without drawing: erases the background if requested and validates.
void defaultPaint(Wnd* w) {
    uint16_t h = w->h;
    bool erase = w->erase;
    Region inv = w->invalid;
    w->invalid = Region();
    w->erase = false;
    if (erase && !inv.empty()) {
        uint16_t hdc = dcCreateForWindow(h, true, true);
        DC* dc = dcGet(hdc);
        dc->hasPaintRgn = true;
        dc->paintRgn = inv.offset(w->cr.l, w->cr.t);
        sendMessage(h, WM_ERASEBKGND, hdc, 0);
        dcRelease(hdc);
    }
}

uint32_t defWindowProc(Wnd* w, uint32_t msg, uint32_t wp, uint32_t lp) {
    switch (msg) {
        case WM_NCCREATE: return 1;
        case WM_NCPAINT: paintNC(w); return 0;
        case WM_NCACTIVATE: w->ncDirty = true; return 1;
        case WM_ERASEBKGND: {
            uint16_t br = w->cls ? w->cls->hbrBackground : 0;
            if (!br) return 0;
            DC* dc = dcGet((uint16_t)wp);
            if (!dc) return 0;
            fillRectDC(dc, Rect(0, 0, w->cr.w(), w->cr.h()), br);
            return 1;
        }
        case WM_PAINT: defaultPaint(w); return 0;
        case WM_CLOSE: destroyWindow(w->h); return 0;
        case WM_SETTEXT: w->text = g.str(lp); w->ncDirty = true; return 1;
        case WM_GETTEXT: return (uint32_t)g.wstr(lp, w->text, wp);
        case WM_GETTEXTLENGTH: return (uint32_t)w->text.size();
        case WM_SETCURSOR: {
            int hit = (int16_t)lp;
            if (hit == 1 && w->cls && w->cls->hCursor) { g_sys.cursor = w->cls->hCursor; return 1; }
            if (hit == 1 && (w->style & WS_CHILD)) {
                // let the parent decide first (Windows sends to parent before child)
                return 0;
            }
            g_sys.cursor = 0;
            return 1;
        }
        case WM_MOUSEACTIVATE: return 1;
        case WM_ACTIVATE:
            if (wp && !(w->style & WS_CHILD)) setFocus(w->h);
            return 0;
        case WM_SYSCOMMAND:
            if ((wp & 0xfff0) == 0xf060) postMessage(w->h, WM_CLOSE, 0, 0);
            return 0;
        case WM_NCLBUTTONDOWN: {
            int hit = wp;
            int x = (int16_t)lp, y = (int16_t)(lp >> 16);
            if (hit == 5) { menuMouse(1, x, y); return 0; }
            if (hit == 20) { sendMessage(w->h, WM_SYSCOMMAND, 0xf060, 0); return 0; }
            if (hit == 7) { scrollBarClick(w, true, x, y); return 0; }
            if (hit == 6) { scrollBarClick(w, false, x, y); return 0; }
            return 0;
        }
        case WM_SYSKEYDOWN:
            if (wp == 0x73) postMessage(topLevel(w)->h, WM_CLOSE, 0, 0);  // Alt+F4
            else menuKey(wp, true);
            return 0;
        case WM_KEYDOWN:
            if (wp == 0x79) menuKey(wp, true);  // F10
            return 0;
        case WM_CTLCOLORMSGBOX: case WM_CTLCOLOREDIT: case WM_CTLCOLORLISTBOX: case WM_CTLCOLORBTN:
        case WM_CTLCOLORDLG: case WM_CTLCOLORSCROLLBAR: case WM_CTLCOLORSTATIC: {
            DC* dc = dcGet((uint16_t)wp);
            bool white = msg == WM_CTLCOLOREDIT || msg == WM_CTLCOLORLISTBOX;
            if (dc) { dc->textColor = 0; dc->bkColor = white ? 0xffffff : 0xc0c0c0; }
            return white ? 6 : 16;  // COLOR_WINDOW + 1 / COLOR_3DFACE + 1 system colour brushes
        }
        case WM_QUERYENDSESSION: return 1;
        case WM_GETFONT: return w->font;
        case WM_SETFONT: w->font = (uint16_t)wp; return 0;
        case WM_NCHITTEST: return (uint32_t)ncHitTest(w, (int16_t)lp, (int16_t)(lp >> 16));
    }
    return 0;
}

// ---------------------------------------------------------------------------
// scroll bars on windows (WS_VSCROLL / WS_HSCROLL)
void scrollBarClick(Wnd* w, bool vert, int x, int y) {
    Rect r = vert ? vscrollRect(w) : hscrollRect(w);
    ScrollInfo& si = vert ? w->vscroll : w->hscroll;
    int sz = vert ? r.w() : r.h();
    int p = vert ? y - r.t : x - r.l;
    int len = vert ? r.h() : r.w();
    uint32_t msg = vert ? WM_VSCROLL : WM_HSCROLL;
    int range = si.max - si.min;
    int track = len - 2 * sz;
    int thumb = range > 0 ? sz + (int)((int64_t)(si.pos - si.min) * (track - sz) / range) : sz;
    int code;
    if (p < sz) code = 0;
    else if (p >= len - sz) code = 1;
    else if (p < thumb) code = 2;
    else if (p >= thumb + sz) code = 3;
    else {
        // drag thumb: track until button release
        int startP = p, startPos = si.pos;
        for (;;) {
            pumpHost(10);
            int np = vert ? g_sys.mouseY - r.t : g_sys.mouseX - r.l;
            int pos = startPos + (track - sz > 0 ? (np - startP) * range / (track - sz) : 0);
            pos = std::max(si.min, std::min(si.max, pos));
            sendMessage(w->h, msg, MAKELONG(5, (uint32_t)pos), 0);
            if (!(g_sys.mouseButtons & 1)) {
                sendMessage(w->h, msg, MAKELONG(4, (uint32_t)pos), 0);
                break;
            }
            present();
        }
        sendMessage(w->h, msg, 8, 0);
        return;
    }
    // auto-repeat while held
    uint32_t next = nowMs() + 350;
    sendMessage(w->h, msg, (uint32_t)code, 0);
    for (;;) {
        pumpHost(10);
        if (!(g_sys.mouseButtons & 1)) break;
        if (nowMs() >= next) { sendMessage(w->h, msg, (uint32_t)code, 0); next = nowMs() + 50; }
        present();
    }
    sendMessage(w->h, msg, 8, 0);
}

// ---------------------------------------------------------------------------
// input -> messages
static uint32_t g_lastClickTime = 0;
static int g_lastClickX = -100, g_lastClickY = -100;
static uint16_t g_lastClickWnd = 0;

static uint16_t keyFlags() {
    uint16_t f = 0;
    if (g_sys.mouseButtons & 1) f |= 1;
    if (g_sys.mouseButtons & 2) f |= 2;
    if (g_sys.keyState[0x10]) f |= 4;
    if (g_sys.keyState[0x11]) f |= 8;
    return f;
}

static Wnd* modalBlocker() {
    // a window is blocked if it is disabled
    return nullptr;
}

static void mouseEvent(int type, int x, int y, int button) {
    g_sys.mouseX = x;
    g_sys.mouseY = y;
    if (type == 1) g_sys.mouseButtons |= (button == 1 ? 1 : 2);
    if (type == 2) g_sys.mouseButtons &= ~(button == 1 ? 1 : 2);
    if (menuMouse(type == 0 ? 0 : (type == 1 ? 1 : 2), x, y)) return;
    int hit = 0;
    uint16_t h;
    if (g_sys.capture && wndGet(g_sys.capture)) { h = g_sys.capture; hit = 1; }
    else h = windowFromPoint(x, y, &hit);
    Wnd* w = wndGet(h);
    if (!w) return;
    (void)modalBlocker;
    if (!g_sys.capture) {
        // WM_SETCURSOR goes to the window; Windows sends it to the parent chain, we approximate
        uint32_t mm = type == 0 ? WM_MOUSEMOVE : (button == 1 ? (type == 1 ? WM_LBUTTONDOWN : WM_LBUTTONUP) : (type == 1 ? WM_RBUTTONDOWN : WM_RBUTTONUP));
        if (!isEnabledDeep(w)) {
            g_sys.cursor = 0;
            if (type == 1) {
                // clicking a disabled window activates its enabled popup (modal dialog)
                Wnd* desk = wndGet(g_sys.desktop);
                if (desk) for (uint16_t c : desk->children) { Wnd* cw = wndGet(c); if (cw && isVisible(cw) && isEnabledDeep(cw)) { bringToTop(cw); setActive(c); break; } }
            }
            return;
        }
        uint32_t handled = 0;
        Wnd* p = w;
        while (p && !handled) {
            handled = sendMessage(p->h, WM_SETCURSOR, h, ((uint32_t)mm << 16) | (uint16_t)hit);
            if (!(p->style & WS_CHILD)) break;
            Wnd* nx = wndGet(p->parent);
            if (handled || !nx) break;
            p = nx;
            if (!handled && p) { handled = 0; }
        }
        if (!handled) g_sys.cursor = w->cls ? w->cls->hCursor : 0;
        w = wndGet(h);
        if (!w) return;
    }
    if (type == 1) {
        Wnd* top = topLevel(w);
        if (top && top->h != g_sys.active && isEnabledDeep(top)) {
            bringToTop(top);
            setActive(top->h);
        }
    }
    if (hit == 1) {
        int cx = x - w->cr.l, cy = y - w->cr.t;
        uint32_t lp = ((uint32_t)(uint16_t)cy << 16) | (uint16_t)cx;
        uint32_t msg;
        if (type == 0) msg = WM_MOUSEMOVE;
        else if (type == 1) {
            msg = button == 1 ? WM_LBUTTONDOWN : WM_RBUTTONDOWN;
            uint32_t t = nowMs();
            if (button == 1 && (w->cls && (w->cls->style & 8)) && h == g_lastClickWnd && t - g_lastClickTime < 500 &&
                abs(x - g_lastClickX) < 4 && abs(y - g_lastClickY) < 4) {
                msg = WM_LBUTTONDBLCLK;
                g_lastClickTime = 0;
            } else if (button == 1) {
                g_lastClickTime = t;
                g_lastClickX = x;
                g_lastClickY = y;
                g_lastClickWnd = h;
            }
        } else msg = button == 1 ? WM_LBUTTONUP : WM_RBUTTONUP;
        // coalesce mouse moves
        if (msg == WM_MOUSEMOVE && !g_sys.queue.empty() && g_sys.queue.back().message == WM_MOUSEMOVE &&
            g_sys.queue.back().hwnd == h) {
            g_sys.queue.back().lParam = lp;
            g_sys.queue.back().wParam = keyFlags();
            return;
        }
        postMessage(h, msg, keyFlags(), lp);
    } else if (hit) {
        uint32_t lp = ((uint32_t)(uint16_t)y << 16) | (uint16_t)x;
        if (type == 1 && button == 1) postMessage(h, WM_NCLBUTTONDOWN, (uint16_t)hit, lp);
        else if (type == 0) {
            if (!g_sys.queue.empty() && g_sys.queue.back().message == WM_NCMOUSEMOVE) g_sys.queue.pop_back();
            postMessage(h, WM_NCMOUSEMOVE, (uint16_t)hit, lp);
        }
    }
}

static void keyEvent(bool down, int vk, bool alt, bool repeat) {
    if (vk <= 0 || vk > 255) return;
    if (down && !g_sys.keyState[vk]) g_sys.keyToggle[vk] = !g_sys.keyToggle[vk];
    g_sys.keyState[vk] = down;
    if (vk == 0x12) return;  // Alt handled as modifier
    if (menuKey(down ? vk : 0, alt) && down) return;
    uint16_t target = g_sys.focus;
    if (!wndGet(target)) target = g_sys.active;
    if (!wndGet(target)) return;
    uint32_t msg = alt ? (down ? WM_SYSKEYDOWN : WM_SYSKEYUP) : (down ? WM_KEYDOWN : WM_KEYUP);
    uint32_t lp = 1 | (alt ? (1u << 29) : 0) | (repeat ? (1u << 30) : 0) | (down ? 0 : (3u << 30));
    postMessage(target, msg, (uint32_t)vk, lp);
}

// Host events collected between guest instructions (see collectHostEvents), handled at the next pump.
static std::deque<host::Event> g_deferred;

void collectHostEvents() {
    host::Event ev;
    while (host::poll(ev)) g_deferred.push_back(ev);
}

void pumpHost(int waitMs) {
    host::Event ev;
    bool any = false;
    if (waitMs > 0) host::wait(waitMs);
    auto next = [&](host::Event& e) -> bool {
        if (!g_deferred.empty()) { e = g_deferred.front(); g_deferred.pop_front(); return true; }
        return host::poll(e);
    };
    while (next(ev)) {
        any = true;
        switch (ev.type) {
            case host::Event::Quit: {
                Wnd* desk = wndGet(g_sys.desktop);
                uint16_t main = 0;
                if (desk) for (uint16_t c : desk->children) { Wnd* w = wndGet(c); if (w && !w->owner) { main = c; } }
                if (wndGet(main) && emu::g_onClose) emu::g_onClose(main);
                else if (wndGet(main)) postMessage(main, WM_CLOSE, 0, 0);
                else g_sys.quit = true;
                break;
            }
            case host::Event::MouseMove: mouseEvent(0, ev.x, ev.y, 0); break;
            case host::Event::MouseDown: mouseEvent(1, ev.x, ev.y, ev.button); break;
            case host::Event::MouseUp: mouseEvent(2, ev.x, ev.y, ev.button); break;
            case host::Event::KeyDown: keyEvent(true, ev.vk, ev.alt, ev.repeat); break;
            case host::Event::KeyUp: keyEvent(false, ev.vk, ev.alt, false); break;
            case host::Event::Text:
                for (unsigned char c : ev.text) if (c >= 32 && c < 128) g_sys.pendingChars.push_back({0, c});
                break;
            default: break;
        }
    }
    (void)any;
    emu::pollAudio();
}

void translateMessage(const Msg& m) {
    if (m.message != WM_KEYDOWN && m.message != WM_SYSKEYDOWN) return;
    uint32_t vk = m.wParam;
    int ch = -1;
    bool shift = g_sys.keyState[0x10];
    if (vk == 8 || vk == 9 || vk == 13 || vk == 27) ch = vk;
    else if (!g_sys.pendingChars.empty()) {
        ch = g_sys.pendingChars.front().second;
        g_sys.pendingChars.pop_front();
    } else if (vk >= 'A' && vk <= 'Z') ch = shift ? vk : vk + 32;
    else if (vk >= '0' && vk <= '9' && !shift) ch = vk;
    else if (vk == ' ') ch = ' ';
    if (g_sys.keyState[0x11] && vk >= 'A' && vk <= 'Z') ch = vk - 'A' + 1;
    if (ch < 0) return;
    Msg c = m;
    c.message = m.message == WM_SYSKEYDOWN ? WM_SYSCHAR : WM_CHAR;
    c.wParam = (uint32_t)ch;
    g_sys.queue.push_front(c);
}

uint32_t dispatchMessage(const Msg& m) {
    if (m.message == WM_TIMER && m.lParam) {
        return callWndProc(m.lParam, m.hwnd, WM_TIMER, m.wParam, nowMs());
    }
    if (m.message == WM_PAINT) {
        Wnd* w = wndGet(m.hwnd);
        if (!w) return 0;
        Region painted = w->invalid.offset(w->cr.l, w->cr.t);
        if (w->ncDirty) sendMessage(m.hwnd, WM_NCPAINT, 0, 0);
        uint32_t r = sendMessage(m.hwnd, WM_PAINT, 0, 0);
        // children that were overdrawn by the parent (no WS_CLIPCHILDREN) must repaint, like Windows does
        w = wndGet(m.hwnd);
        if (w && !(w->style & WS_CLIPCHILDREN)) {
            for (uint16_t ch : w->children) {
                Wnd* c = wndGet(ch);
                if (!c || !isVisible(c)) continue;
                if (painted.intersect(c->wr).empty()) continue;
                c->ncDirty = true;
                Region part = painted.intersect(c->cr).offset(-c->cr.l, -c->cr.t);
                for (auto& rr : part.rects) invalidate(c, &rr, true);
            }
        }
        // If the app didn't validate, do it to avoid an endless paint loop.
        w = wndGet(m.hwnd);
        if (w && !w->invalid.empty()) { w->invalid = Region(); w->erase = false; }
        return r;
    }
    return sendMessage(m.hwnd, m.message, m.wParam, m.lParam);
}

// ---------------------------------------------------------------------------
// software cursor / caret overlay and presentation
struct CursorImg {
    int w = 32, h = 32, hx = 0, hy = 0;
    std::vector<uint8_t> and_, xor_;
};
static std::map<uint16_t, CursorImg> g_cursors;  // by resource handle
uint16_t g_arrowCursor = 0;

static CursorImg arrowCursor() {
    static const char* art[] = {
        "X           ", "XX          ", "X.X         ", "X..X        ", "X...X       ", "X....X      ",
        "X.....X     ", "X......X    ", "X.......X   ", "X........X  ", "X.....XXXXX ", "X..X..X     ",
        "X.X X..X    ", "XX  X..X    ", "X    X..X   ", "     X..X   ", "      X..X  ", "      XXX   "};
    CursorImg c;
    c.and_.assign(32 * 32, 1);
    c.xor_.assign(32 * 32, 0);
    for (int y = 0; y < 18; y++)
        for (int x = 0; x < 12; x++) {
            char ch = art[y][x];
            if (ch == 'X') { c.and_[y * 32 + x] = 0; c.xor_[y * 32 + x] = 0; }
            else if (ch == '.') { c.and_[y * 32 + x] = 0; c.xor_[y * 32 + x] = 1; }
        }
    return c;
}

uint16_t loadCursorResource(uint32_t hInst, uint32_t name) {
    static std::map<std::pair<uint32_t, uint32_t>, uint16_t> loaded;
    auto key = std::make_pair(hInst, name < 0x10000 ? name : 0x10000 + (uint32_t)std::hash<std::string>()(upper(g.str(name))) % 0xfff0000);
    auto it = loaded.find(key);
    if (it != loaded.end()) return it->second;
    auto grp = loadResource(hInst, 12, name);
    if (grp.size() < 6 + 14) return 0;
    uint16_t cid = grp[6 + 12] | (grp[6 + 13] << 8);
    auto d = loadResource(hInst, 1, cid);
    if (d.size() < 4 + 40) return 0;
    CursorImg c;
    c.hx = d[0] | (d[1] << 8);
    c.hy = d[2] | (d[3] << 8);
    const uint8_t* bh = &d[4];
    int bw = bh[4] | (bh[5] << 8);
    int bhh = (bh[8] | (bh[9] << 8)) / 2;
    int ncol = 2;
    const uint8_t* xorBits = bh + 40 + ncol * 4;
    int stride = ((bw + 31) / 32) * 4;
    const uint8_t* andBits = xorBits + stride * bhh;
    if (andBits + stride * bhh > d.data() + d.size()) return 0;
    c.w = bw;
    c.h = bhh;
    c.and_.assign(bw * bhh, 1);
    c.xor_.assign(bw * bhh, 0);
    for (int y = 0; y < bhh; y++)
        for (int x = 0; x < bw; x++) {
            int sy = bhh - 1 - y;
            c.xor_[y * bw + x] = (xorBits[sy * stride + x / 8] >> (7 - (x & 7))) & 1;
            c.and_[y * bw + x] = (andBits[sy * stride + x / 8] >> (7 - (x & 7))) & 1;
        }
    uint16_t h = (uint16_t)(0x4000 + loaded.size());
    g_cursors[h] = c;
    loaded[key] = h;
    return h;
}

// CreateCursor: monochrome AND / XOR masks (1 bpp, rows padded to 16 bits).
uint16_t createCursor(int hx, int hy, int w, int h, uint32_t andBits, uint32_t xorBits) {
    static uint16_t next = 0x4800;
    CursorImg c;
    c.w = w;
    c.h = h;
    c.hx = hx;
    c.hy = hy;
    int stride = ((w + 15) / 16) * 2;
    c.and_.assign((size_t)w * h, 1);
    c.xor_.assign((size_t)w * h, 0);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            c.and_[y * w + x] = (g.rb(andBits + y * stride + x / 8) >> (7 - (x & 7))) & 1;
            c.xor_[y * w + x] = (g.rb(xorBits + y * stride + x / 8) >> (7 - (x & 7))) & 1;
        }
    g_cursors[next] = c;
    return next++;
}

static uint64_t g_lastPresent = 0;

// The application's main window: the first visible top-level window that has a menu bar.
Wnd* mainAppWindow() {
    Wnd* desk = wndGet(g_sys.desktop);
    if (!desk) return nullptr;
    for (uint16_t c : desk->children) {
        Wnd* w = wndGet(c);
        if (w && isVisible(w) && w->hmenu && !(w->style & WS_CHILD)) return w;
    }
    // no menu bar: the largest visible captioned top-level window without an owner
    Wnd* best = nullptr;
    for (uint16_t c : desk->children) {
        Wnd* w = wndGet(c);
        if (!w || !isVisible(w) || (w->style & WS_CHILD) || w->owner || (w->style & WS_CAPTION) != WS_CAPTION) continue;
        if (!best || w->wr.w() * w->wr.h() > best->wr.w() * best->wr.h()) best = w;
    }
    return best;
}

// Renders the screen plus caret and cursor overlays into an RGBA buffer.
void composeFrame(std::vector<uint32_t>& rgba) {
    rgba.resize(Sys::W * Sys::H);
    for (int i = 0; i < Sys::W * Sys::H; i++) rgba[i] = 0xff000000u | g_sys.screen[i];
    // caret
    if (g_sys.caretWnd && g_sys.caretHide <= 0 && ((nowMs() / 530) & 1) == 0) {
        Wnd* w = wndGet(g_sys.caretWnd);
        if (w && isVisible(w)) {
            Rect r = Rect(g_sys.caretX, g_sys.caretY, g_sys.caretX + std::max(1, g_sys.caretW), g_sys.caretY + g_sys.caretH)
                         .offset(w->cr.l, w->cr.t)
                         .inter(w->cr);
            for (int y = r.t; y < r.b; y++)
                for (int x = r.l; x < r.r; x++) rgba[y * Sys::W + x] ^= 0x00ffffff;
        }
    }
    overlayCursor(rgba, Sys::W, Sys::H);
}

void overlayCursor(std::vector<uint32_t>& rgba, int W, int H) {
    if (g_sys.cursorShow >= 0) {
        CursorImg ci;
        auto it = g_cursors.find(g_sys.cursor);
        if (it != g_cursors.end()) ci = it->second;
        else { static CursorImg arrow = arrowCursor(); ci = arrow; }
        int ox = g_sys.mouseX - ci.hx, oy = g_sys.mouseY - ci.hy;
        for (int y = 0; y < ci.h; y++)
            for (int x = 0; x < ci.w; x++) {
                int px = ox + x, py = oy + y;
                if (px < 0 || py < 0 || px >= W || py >= H) continue;
                uint32_t& d = rgba[py * W + px];
                bool a = ci.and_[y * ci.w + x], xr = ci.xor_[y * ci.w + x];
                if (!a) d = xr ? 0xffffffffu : 0xff000000u;
                else if (xr) d ^= 0x00ffffff;
            }
    }
}

void present(bool force) {
    uint64_t t = host::ticks();
    if (t - g_lastPresent < 15 && !force) return;
    g_lastPresent = t;
    static std::vector<uint32_t> rgba;
    int fw = 0, fh = 0;
    if (emu::ddrawCompose(rgba, fw, fh)) {  // the game's full-screen DirectDraw display
        if (Wnd* mw = mainAppWindow()) {
            static std::string lastTitle;
            if (mw->text != lastTitle) { lastTitle = mw->text; host::setTitle(mw->text); }
        }
        overlayCursor(rgba, fw, fh);
        host::present(rgba.data(), fw, fh);
        return;
    }
    composeFrame(rgba);
    // Show only the game's main window (menu bar and client area); before it exists, the whole screen.
    Rect crop(0, 0, Sys::W, Sys::H);
    if (Wnd* mw = mainAppWindow()) {
        static std::string lastTitle;
        if (mw->text != lastTitle) { lastTitle = mw->text; host::setTitle(mw->text); }
        Rect mb = menuBarRect(mw);
        crop = Rect(mw->wr.l, mb.t, mw->wr.r, mw->wr.b).inter(Rect(0, 0, Sys::W, Sys::H));
        // grow to include any popup (dialog, menu) that sticks out
        Wnd* desk = wndGet(g_sys.desktop);
        if (desk) for (uint16_t c : desk->children) { Wnd* w = wndGet(c); if (w && w != mw && isVisible(w)) crop = crop.unite(w->wr.inter(Rect(0, 0, Sys::W, Sys::H))); }
    }
    host::present(rgba.data(), Sys::W, Sys::H, crop.l, crop.t, crop.w(), crop.h());
}

// ---------------------------------------------------------------------------
// message retrieval
static Wnd* findPaintWindow(Wnd* w) {
    if (!w || !isVisible(w)) return nullptr;
    if (!w->invalid.empty()) return w;
    for (uint16_t c : w->children) {
        Wnd* r = findPaintWindow(wndGet(c));
        if (r) return r;
    }
    return nullptr;
}

static void ncPaintTree(Wnd* w) {
    if (!w || !isVisible(w)) return;
    if (w->ncDirty) sendMessage(w->h, WM_NCPAINT, 0, 0);
    w = wndGet(w->h);
    if (!w) return;
    for (int i = (int)w->children.size() - 1; i >= 0; i--) ncPaintTree(wndGet(w->children[i]));
}

static uint32_t g_minMsg = 0, g_maxMsg = 0;
static bool inRange(uint32_t msg) { return (!g_minMsg && !g_maxMsg) || (msg >= g_minMsg && msg <= g_maxMsg); }
static bool matchFilter(const Msg& m, uint16_t filter) {
    if (!inRange(m.message)) return false;
    if (!filter) return true;
    return m.hwnd == filter;
}

bool getMessage(Msg& m, bool remove, bool wait, uint16_t filter, uint32_t minMsg, uint32_t maxMsg) {
    g_minMsg = minMsg;
    g_maxMsg = maxMsg;
    for (;;) {
        if (g_sys.quit && inRange(WM_QUIT)) { m = Msg(); m.message = WM_QUIT; return true; }
        if (g_sys.quit && !wait) return false;
        pumpHost(0);
        for (auto it = g_sys.queue.begin(); it != g_sys.queue.end(); ++it) {
            if (!matchFilter(*it, filter)) continue;
            m = *it;
            if (remove) g_sys.queue.erase(it);
            return true;
        }
        if (g_sys.quitPosted && !filter && inRange(WM_QUIT)) {
            m = Msg();
            m.message = WM_QUIT;
            m.wParam = (uint32_t)g_sys.quitCode;
            if (remove) g_sys.quitPosted = false;
            return true;
        }
        // non-client painting happens immediately
        Wnd* desk = wndGet(g_sys.desktop);
        if (desk) for (int i = (int)desk->children.size() - 1; i >= 0; i--) ncPaintTree(wndGet(desk->children[i]));
        // paint (back to front so that popups end on top)
        if (desk && inRange(WM_PAINT)) {
            Wnd* pw = nullptr;
            for (int i = (int)desk->children.size() - 1; i >= 0 && !pw; i--) {
                Wnd* tw = findPaintWindow(wndGet(desk->children[i]));
                if (tw && (!filter || tw->h == filter)) pw = tw;
            }
            if (pw) {
                m = Msg();
                m.hwnd = pw->h;
                m.message = WM_PAINT;
                m.time = nowMs();
                return true;
            }
        }
        // timers
        uint64_t now = nowMs();
        Timer* due = nullptr;
        if (inRange(WM_TIMER)) for (auto& t : g_sys.timers)
            if (t.next <= now && (!filter || t.hwnd == filter) && (!due || t.next < due->next)) due = &t;
        if (due) {
            m = Msg();
            m.hwnd = due->hwnd;
            m.message = WM_TIMER;
            m.wParam = due->id;
            m.lParam = due->proc;
            m.time = (uint32_t)now;
            if (remove) due->next = now + std::max<uint32_t>(due->interval, 1);
            return true;
        }
        present();
        if (!wait) {
            emu::onIdle();
            return false;
        }
        // sleep until the next timer or input
        uint64_t next = now + 16;
        for (auto& t : g_sys.timers) next = std::min<uint64_t>(next, t.next);
        int ms = (int)std::max<int64_t>(1, (int64_t)next - (int64_t)nowMs());
        emu::onIdle();
        pumpHost(std::min(ms, 16));
        if (!emu::cpu->fault.empty() || emu::cpu->halted) { m = Msg(); m.message = WM_QUIT; return true; }
    }
}

// ---------------------------------------------------------------------------
// menu / accelerator helpers

}  // namespace ui

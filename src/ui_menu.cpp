// Menus: menu bars, cascading popup menus, TrackPopupMenu, and the menu API (Windows 95 look).
#include <algorithm>
#include <cstring>

#include "host.h"
#include "ui.h"

namespace ui {

enum : uint32_t {
    MF_GRAYED = 1, MF_DISABLED = 2, MF_BITMAP = 4, MF_CHECKED = 8, MF_POPUP = 0x10, MF_END = 0x80,
    MF_OWNERDRAW = 0x100, MF_BYPOSITION = 0x400, MF_SEPARATOR = 0x800, MF_DEFAULT = 0x1000, MF_HELP = 0x4000
};

Menu* menuGet(uint16_t h) {
    auto it = g_sys.menus.find(h);
    return it == g_sys.menus.end() ? nullptr : it->second.get();
}

uint16_t menuCreate(bool popup) {
    auto m = std::make_unique<Menu>();
    m->h = g_sys.nextMenu;
    g_sys.nextMenu += 4;
    m->isPopup = popup;
    uint16_t h = m->h;
    g_sys.menus[h] = std::move(m);
    return h;
}

static std::string utf16Latin1(const std::vector<uint8_t>& d, size_t& p) {
    std::string s;
    while (p + 2 <= d.size()) {
        uint16_t c = d[p] | (d[p + 1] << 8);
        p += 2;
        if (!c) break;
        s.push_back(c < 256 ? (char)c : '?');
    }
    return s;
}

static size_t parseItems(const std::vector<uint8_t>& d, size_t p, uint16_t hmenu) {
    while (p + 2 <= d.size()) {
        MenuItem it;
        it.flags = d[p] | (d[p + 1] << 8);
        p += 2;
        bool popup = it.flags & MF_POPUP;
        if (!popup) { it.id = d[p] | (d[p + 1] << 8); p += 2; }
        it.text = utf16Latin1(d, p);
        bool end = it.flags & MF_END;
        it.flags &= ~MF_END;
        if (!popup && it.id == 0 && it.text.empty()) it.flags |= MF_SEPARATOR;
        if (popup) {
            it.popup = menuCreate(true);
            p = parseItems(d, p, it.popup);
        }
        menuGet(hmenu)->items.push_back(it);
        if (end) break;
    }
    return p;
}

uint16_t menuLoad(const std::vector<uint8_t>& res) {
    if (res.size() < 4) return 0;
    uint16_t version = res[0] | (res[1] << 8);
    if (version != 0) emu::log("menuLoad: extended menu templates are not supported");
    uint16_t h = menuCreate(false);
    size_t off = 4 + (res[2] | (res[3] << 8));
    parseItems(res, off, h);
    return h;
}

MenuItem* menuFindItem(uint16_t hmenu, uint32_t idOrPos, bool byPosition, Menu** owner) {
    Menu* m = menuGet(hmenu);
    if (!m) return nullptr;
    if (byPosition) {
        if (idOrPos >= m->items.size()) return nullptr;
        if (owner) *owner = m;
        return &m->items[idOrPos];
    }
    for (auto& it : m->items) {
        if (!(it.flags & MF_POPUP) && it.id == idOrPos) { if (owner) *owner = m; return &it; }
        if (it.flags & MF_POPUP) {
            if (MenuItem* r = menuFindItem(it.popup, idOrPos, false, owner)) return r;
        }
    }
    return nullptr;
}

static std::string stripAmp(const std::string& s, int* ul = nullptr) {
    std::string o;
    if (ul) *ul = -1;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '&') {
            if (i + 1 < s.size() && s[i + 1] == '&') { o.push_back('&'); i++; continue; }
            if (ul) *ul = (int)o.size();
            continue;
        }
        o.push_back(s[i]);
    }
    return o;
}

int menuBarHeight(Wnd* w) {
    (void)w;
    return 19;
}

static void layoutBar(Wnd* w, Menu* m) {
    Rect bar = menuBarRect(w);
    FontInst* f = sysFont();
    int x = 0;
    for (auto& it : m->items) {
        std::string t = stripAmp(it.text);
        int iw = f->textWidth(t) + 14;
        it.rc = Rect(x, 1, x + iw, bar.h() - 1);
        x += iw;
    }
}

static void drawItemText(const Rect& r, const std::string& text, uint8_t color, FontInst* f, const Rect& clip, int leftPad,
                         int rightPad, bool emboss) {
    int ul;
    std::string label = text, accel;
    size_t tab = label.find('\t');
    if (tab != std::string::npos) { accel = label.substr(tab + 1); label = label.substr(0, tab); }
    std::string t = stripAmp(label, &ul);
    int ty = r.t + (r.h() - f->height) / 2;
    auto draw = [&](int dx, int dy, uint8_t c) {
        drawTextScreen(r.l + leftPad + dx, ty + dy, t, c, f, clip);
        if (ul >= 0 && ul < (int)t.size()) {
            int ux = r.l + leftPad + dx + f->textWidth(t.substr(0, ul));
            int uw = f->textWidth(t.substr(ul, 1));
            fillRectScreen(Rect(ux, ty + dy + f->ascent + 1, ux + uw, ty + dy + f->ascent + 2).inter(clip), c);
        }
        if (!accel.empty()) {
            int aw = f->textWidth(accel);
            drawTextScreen(r.r - aw - rightPad + dx, ty + dy, accel, c, f, clip);
        }
    };
    if (emboss) draw(1, 1, C_WHITE);
    draw(0, 0, color);
}

// ---------------------------------------------------------------------------
// tracking state
struct Level {
    uint16_t hmenu = 0;
    uint16_t wnd = 0;   // popup window
    int hot = -1;
    int parentItem = -1;  // item of the previous level that opened this one
};

static struct Track {
    bool active = false;
    uint16_t owner = 0;     // receives WM_COMMAND / WM_INITMENUPOPUP
    bool fromBar = false;
    int barItem = -1;       // open menu bar item
    std::vector<Level> levels;
    uint32_t tpmFlags = 0;
    bool popupMode = false; // TrackPopupMenu
    uint32_t result = 0;
    bool buttonDownSeen = false;
} g_mt;

bool menuActive() { return g_mt.active; }

static int itemHeight(const MenuItem& it) { return (it.flags & MF_SEPARATOR) ? 8 : sysFont()->height + 5; }

static Level* levelOfWnd(uint16_t h) {
    for (auto& l : g_mt.levels) if (l.wnd == h) return &l;
    return nullptr;
}

static uint32_t popupProc(Wnd* w, uint32_t msg, uint32_t wp, uint32_t lp) {
    if (msg == WM_PAINT) {
        Level* lv = levelOfWnd(w->h);
        Menu* m = lv ? menuGet(lv->hmenu) : nullptr;
        Rect r = w->wr;
        Region vis = visibleRegion(w, false);
        Rect clip = vis.bounds();
        std::vector<uint32_t> save = g_sys.screen;
        fillRectScreen(r, C_LTGRAY);
        extern void drawEdgeScreen(const Rect& r, bool raised, bool outerOnly);
        drawEdgeScreen(r, true, false);
        if (m) {
            FontInst* f = sysFont();
            int y = r.t + 3;
            for (size_t i = 0; i < m->items.size(); i++) {
                auto& it = m->items[i];
                int ih = itemHeight(it);
                Rect ir(r.l + 3, y, r.r - 3, y + ih);
                if (it.flags & MF_SEPARATOR) {
                    fillRectScreen(Rect(ir.l + 1, y + 3, ir.r - 1, y + 4), C_DKGRAY);
                    fillRectScreen(Rect(ir.l + 1, y + 4, ir.r - 1, y + 5), C_WHITE);
                } else {
                    bool hot = lv->hot == (int)i;
                    bool grayed = it.flags & MF_GRAYED;
                    if (hot) fillRectScreen(ir, C_DKBLUE);
                    uint8_t col = grayed ? C_DKGRAY : (hot ? C_WHITE : C_BLACK);
                    if (it.flags & MF_CHECKED) {
                        int cx = ir.l + 5, cy = ir.t + ih / 2 - 1;
                        for (int k = 0; k < 3; k++) fillRectScreen(Rect(cx + k, cy + k - 1, cx + k + 1, cy + k + 2), col);
                        for (int k = 0; k < 4; k++) fillRectScreen(Rect(cx + 3 + k, cy + 1 - k, cx + 4 + k, cy + 4 - k), col);
                    }
                    drawItemText(ir, it.text, col, f, ir, 18, 16, grayed && !hot);
                    if (it.flags & MF_POPUP) {  // submenu arrow
                        int ax = ir.r - 9, ay = ir.t + ih / 2;
                        for (int k = 0; k < 4; k++) fillRectScreen(Rect(ax + k, ay - 3 + k, ax + k + 1, ay + 4 - k), col);
                    }
                }
                y += ih;
            }
        }
        Region keep = Region(Rect(0, 0, Sys::W, Sys::H)).subtract(vis);
        for (auto& kr : keep.rects)
            for (int yy = kr.t; yy < kr.b; yy++) memcpy(&g_sys.screen[yy * Sys::W + kr.l], &save[yy * Sys::W + kr.l], kr.w() * 4);
        (void)clip;
        w->invalid = Region();
        w->erase = false;
        w->ncDirty = false;
        return 0;
    }
    if (msg == WM_ERASEBKGND || msg == WM_NCPAINT) return 1;
    if (msg == WM_MOUSEACTIVATE) return 3;  // MA_NOACTIVATE
    return defWindowProc(w, msg, wp, lp);
}

static void ensureClass() {
    static bool reg = false;
    if (reg) return;
    reg = true;
    auto c = std::make_unique<WndClass>();
    c->name = "#32768";
    c->wndProc = makeNativeWndProc(popupProc);
    c->style = 0x800;  // CS_SAVEBITS
    g_sys.classes["#32768"] = std::move(c);
}

static void closeLevelsFrom(size_t idx) {
    while (g_mt.levels.size() > idx) {
        uint16_t w = g_mt.levels.back().wnd;
        g_mt.levels.pop_back();
        if (w) destroyWindow(w);
    }
}

static Rect popupSize(Menu* pm) {
    FontInst* f = sysFont();
    int width = 0, height = 6;
    for (auto& pi : pm->items) {
        std::string label = pi.text, accel;
        size_t tab = label.find('\t');
        if (tab != std::string::npos) { accel = label.substr(tab + 1); label = label.substr(0, tab); }
        int iw = f->textWidth(stripAmp(label)) + 18 + 22 + (accel.empty() ? 0 : f->textWidth(accel) + 16);
        width = std::max(width, iw);
        height += itemHeight(pi);
    }
    return Rect(0, 0, width + 6, height);
}

// Opens a popup level at screen position (x, y); flips to stay on screen.
static void openLevel(uint16_t hmenu, int x, int y, int parentItem, int altX, int altY) {
    Menu* pm = menuGet(hmenu);
    if (!pm) return;
    Wnd* ow = wndGet(g_mt.owner);
    if (ow) {
        int idx = parentItem >= 0 ? parentItem : (g_mt.fromBar ? g_mt.barItem : 0);
        sendMessage(g_mt.owner, WM_INITMENUPOPUP, hmenu, MAKELONG((uint32_t)idx, 0));
    }
    pm = menuGet(hmenu);
    if (!pm) return;
    ensureClass();
    Rect sz = popupSize(pm);
    int w = sz.w(), h = sz.h();
    if (x + w > Sys::W) x = altX >= 0 ? altX - w : Sys::W - w;
    if (y + h > Sys::H) y = altY >= 0 ? std::max(0, altY - h) : std::max(0, Sys::H - h);
    if (x < 0) x = 0;
    Level lv;
    lv.hmenu = hmenu;
    lv.parentItem = parentItem;
    g_mt.levels.push_back(lv);
    uint16_t pw = createWindow(WS_EX_TOPMOST, "#32768", "", WS_POPUP, x, y, w, h, g_mt.owner, 0, 0, 0);
    g_mt.levels.back().wnd = pw;
    if (Wnd* p = wndGet(pw)) {
        p->style |= WS_VISIBLE;
        bringToTop(p);
        invalidateTree(p, p->wr);
    }
}

static void openBarItem(Wnd* w, int idx) {
    closeLevelsFrom(0);
    Menu* bar = menuGet(w->hmenu);
    g_mt.barItem = idx;
    w->ncDirty = true;
    if (!bar || idx < 0 || idx >= (int)bar->items.size()) return;
    MenuItem& it = bar->items[idx];
    if (!(it.flags & MF_POPUP)) return;
    Rect barR = menuBarRect(w);
    openLevel(it.popup, barR.l + it.rc.l, barR.t + it.rc.b, -1, barR.l + it.rc.r, barR.t);
}

static void startTracking(uint16_t owner, bool fromBar) {
    g_mt = Track();
    g_mt.active = true;
    g_mt.owner = owner;
    g_mt.fromBar = fromBar;
    sendMessage(owner, WM_ENTERMENULOOP, g_mt.popupMode ? 1 : 0, 0);
    if (fromBar) {
        Wnd* w = wndGet(owner);
        if (w) sendMessage(owner, WM_INITMENU, w->hmenu, 0);
    }
}

static void endTracking() {
    closeLevelsFrom(0);
    uint16_t owner = g_mt.owner;
    bool wasBar = g_mt.fromBar;
    g_mt.active = false;
    g_mt.barItem = -1;
    if (Wnd* w = wndGet(owner)) {
        if (wasBar) w->ncDirty = true;
        sendMessage(owner, WM_MENUSELECT, MAKELONG(0, 0xffff), 0);
        sendMessage(owner, WM_EXITMENULOOP, g_mt.popupMode ? 1 : 0, 0);
    }
}

static void choose(const MenuItem& it) {
    if (it.flags & (MF_GRAYED | MF_DISABLED | MF_SEPARATOR | MF_POPUP)) return;
    uint16_t owner = g_mt.owner;
    bool popup = g_mt.popupMode;
    uint32_t flags = g_mt.tpmFlags;
    g_mt.result = it.id;
    endTracking();
    if (!popup || !(flags & 0x100)) postMessage(owner, WM_COMMAND, MAKELONG(it.id, 0), 0);
}

static void setHot(size_t level, int hot) {
    Level& lv = g_mt.levels[level];
    if (lv.hot == hot) return;
    lv.hot = hot;
    if (Wnd* pw = wndGet(lv.wnd)) invalidate(pw, nullptr, false);
    Menu* m = menuGet(lv.hmenu);
    if (m && hot >= 0 && hot < (int)m->items.size()) {
        auto& it = m->items[hot];
        uint32_t idOrPos = (it.flags & MF_POPUP) ? (uint32_t)hot : it.id;
        sendMessage(g_mt.owner, WM_MENUSELECT, MAKELONG(idOrPos, it.flags & 0xffff), lv.hmenu);
    }
}

// Opens the submenu of the hot item of `level` (if it has one) and closes any deeper levels.
static void syncSubmenu(size_t level, bool open) {
    Level& lv = g_mt.levels[level];
    Menu* m = menuGet(lv.hmenu);
    int hot = lv.hot;
    if (g_mt.levels.size() > level + 1 && g_mt.levels[level + 1].parentItem == hot) return;
    closeLevelsFrom(level + 1);
    if (!open || !m || hot < 0 || hot >= (int)m->items.size()) return;
    MenuItem& it = m->items[hot];
    if (!(it.flags & MF_POPUP) || (it.flags & MF_GRAYED)) return;
    Wnd* pw = wndGet(lv.wnd);
    if (!pw) return;
    int y = pw->wr.t + 3;
    for (int i = 0; i < hot; i++) y += itemHeight(m->items[i]);
    openLevel(it.popup, pw->wr.r - 3, y - 3, hot, pw->wr.l + 3, -1);
}

static int hitItem(Level& lv, int x, int y) {
    Wnd* pw = wndGet(lv.wnd);
    Menu* m = menuGet(lv.hmenu);
    if (!pw || !m) return -1;
    int yy = pw->wr.t + 3;
    for (size_t i = 0; i < m->items.size(); i++) {
        int ih = itemHeight(m->items[i]);
        if (y >= yy && y < yy + ih && x >= pw->wr.l && x < pw->wr.r && !(m->items[i].flags & MF_SEPARATOR)) return (int)i;
        yy += ih;
    }
    return -1;
}

// type: 0 move, 1 button down, 2 button up
bool menuMouse(int type, int x, int y) {
    if (!g_mt.active) {
        if (type != 1) return false;
        int hit;
        uint16_t h = windowFromPoint(x, y, &hit);
        Wnd* w = wndGet(h);
        if (!w || hit != 5 || !w->hmenu || !isEnabledDeep(w)) return false;
        Menu* bar = menuGet(w->hmenu);
        if (!bar) return false;
        Rect br = menuBarRect(w);
        layoutBar(w, bar);
        for (size_t i = 0; i < bar->items.size(); i++) {
            if (bar->items[i].rc.offset(br.l, br.t).contains(x, y)) {
                startTracking(h, true);
                g_mt.buttonDownSeen = true;
                if (Wnd* ww = wndGet(h)) openBarItem(ww, (int)i);
                return true;
            }
        }
        return false;
    }
    if (type == 1) g_mt.buttonDownSeen = true;
    // popup levels, deepest first
    for (int li = (int)g_mt.levels.size() - 1; li >= 0; li--) {
        Wnd* pw = wndGet(g_mt.levels[li].wnd);
        if (!pw || !pw->wr.contains(x, y)) continue;
        int hot = hitItem(g_mt.levels[li], x, y);
        if (hot >= 0) {
            setHot((size_t)li, hot);
            syncSubmenu((size_t)li, true);
            Menu* m = menuGet(g_mt.levels[li].hmenu);
            if (type == 2 && m && hot < (int)m->items.size()) {
                MenuItem it = m->items[hot];
                if (!(it.flags & MF_POPUP)) choose(it);
            }
        }
        return true;
    }
    // the menu bar
    Wnd* w = g_mt.fromBar ? wndGet(g_mt.owner) : nullptr;
    if (w) {
        Menu* bar = menuGet(w->hmenu);
        Rect br = menuBarRect(w);
        if (bar && br.contains(x, y)) {
            for (size_t i = 0; i < bar->items.size(); i++) {
                if (!bar->items[i].rc.offset(br.l, br.t).contains(x, y)) continue;
                if ((int)i != g_mt.barItem && (type == 0 || type == 1)) openBarItem(w, (int)i);
                else if (type == 1 && (int)i == g_mt.barItem) endTracking();
                return true;
            }
            if (type == 1) endTracking();
            return true;
        }
    }
    if (type == 1 || (type == 2 && g_mt.popupMode && g_mt.buttonDownSeen)) { endTracking(); return true; }
    // moving outside: un-highlight the deepest level unless it has an open submenu
    if (type == 0 && !g_mt.levels.empty()) {
        size_t li = g_mt.levels.size() - 1;
        if (g_mt.levels[li].hot >= 0) setHot(li, -1);
    }
    return true;
}

bool menuKey(uint32_t vk, bool alt) {
    if (!g_mt.active) {
        if (!vk || !alt) return false;
        Wnd* w = wndGet(g_sys.active);
        while (w && (w->style & WS_CHILD)) w = wndGet(w->parent);
        if (!w || !w->hmenu || !isEnabledDeep(w)) return false;
        Menu* bar = menuGet(w->hmenu);
        if (!bar) return false;
        if (vk == 0x79) {  // F10
            startTracking(w->h, true);
            if (Wnd* ww = wndGet(w->h)) openBarItem(ww, 0);
            return true;
        }
        for (size_t i = 0; i < bar->items.size(); i++) {
            int ul;
            std::string t = stripAmp(bar->items[i].text, &ul);
            if (ul >= 0 && toupper((unsigned char)t[ul]) == (int)vk) {
                uint16_t h = w->h;
                startTracking(h, true);
                if (Wnd* ww = wndGet(h)) openBarItem(ww, (int)i);
                if (!g_mt.levels.empty()) setHot(0, -1);
                return true;
            }
        }
        return false;
    }
    if (!vk) return true;
    Wnd* w = g_mt.fromBar ? wndGet(g_mt.owner) : nullptr;
    Menu* bar = w ? menuGet(w->hmenu) : nullptr;
    if (g_mt.levels.empty() && !bar) { endTracking(); return true; }
    size_t li = g_mt.levels.empty() ? 0 : g_mt.levels.size() - 1;
    Menu* pm = g_mt.levels.empty() ? nullptr : menuGet(g_mt.levels[li].hmenu);
    int nbar = bar ? (int)bar->items.size() : 0;
    switch (vk) {
        case 0x1b:  // Escape
            if (g_mt.levels.size() > 1) closeLevelsFrom(g_mt.levels.size() - 1);
            else endTracking();
            return true;
        case 0x25:  // left
            if (g_mt.levels.size() > 1) { closeLevelsFrom(g_mt.levels.size() - 1); return true; }
            if (bar && nbar) openBarItem(w, (g_mt.barItem + nbar - 1) % nbar);
            return true;
        case 0x27: {  // right
            if (pm && g_mt.levels[li].hot >= 0 && (pm->items[g_mt.levels[li].hot].flags & MF_POPUP)) {
                syncSubmenu(li, true);
                if (g_mt.levels.size() > li + 1) {
                    Menu* sm = menuGet(g_mt.levels[li + 1].hmenu);
                    for (size_t k = 0; sm && k < sm->items.size(); k++)
                        if (!(sm->items[k].flags & MF_SEPARATOR)) { setHot(li + 1, (int)k); break; }
                }
                return true;
            }
            if (bar && nbar) openBarItem(w, (g_mt.barItem + 1) % nbar);
            return true;
        }
        case 0x26: case 0x28: {
            if (!pm || pm->items.empty()) return true;
            int c = (int)pm->items.size();
            int h = g_mt.levels[li].hot;
            for (int k = 0; k < c; k++) {
                h = vk == 0x28 ? (h + 1) % c : (h - 1 + c) % c;
                if (!(pm->items[h].flags & MF_SEPARATOR)) break;
            }
            setHot(li, h);
            closeLevelsFrom(li + 1);
            return true;
        }
        case 0x0d: {
            if (pm && g_mt.levels[li].hot >= 0) {
                MenuItem it = pm->items[g_mt.levels[li].hot];
                if (it.flags & MF_POPUP) return menuKey(0x27, false);
                choose(it);
            }
            return true;
        }
    }
    if (pm && vk >= '0' && vk <= 'Z') {
        for (size_t i = 0; i < pm->items.size(); i++) {
            int ul;
            std::string t = stripAmp(pm->items[i].text, &ul);
            if (ul >= 0 && toupper((unsigned char)t[ul]) == (int)vk) {
                setHot(li, (int)i);
                MenuItem it = pm->items[i];
                if (it.flags & MF_POPUP) return menuKey(0x27, false);
                choose(it);
                return true;
            }
        }
    }
    return true;
}

void menuDrawBar(Wnd* w) {
    Menu* m = menuGet(w->hmenu);
    Rect bar = menuBarRect(w);
    fillRectScreen(bar, C_LTGRAY);
    if (!m) return;
    layoutBar(w, m);
    FontInst* f = sysFont();
    for (size_t i = 0; i < m->items.size(); i++) {
        auto& it = m->items[i];
        Rect r = it.rc.offset(bar.l, bar.t).inter(bar);
        bool open = g_mt.active && g_mt.fromBar && g_mt.owner == w->h && g_mt.barItem == (int)i;
        if (open) fillRectScreen(r, C_DKBLUE);
        bool grayed = it.flags & MF_GRAYED;
        uint8_t col = grayed ? C_DKGRAY : (open ? C_WHITE : C_BLACK);
        drawItemText(r, it.text, col, f, bar, 7, 0, grayed && !open);
    }
}

uint32_t trackPopupMenu(uint16_t hmenu, uint32_t flags, int x, int y, uint16_t owner) {
    Menu* m = menuGet(hmenu);
    if (!m || g_mt.active) return 0;
    g_mt = Track();
    g_mt.popupMode = true;
    g_mt.tpmFlags = flags;
    g_mt.active = true;
    g_mt.owner = owner;
    sendMessage(owner, WM_ENTERMENULOOP, 1, 0);
    Rect sz = popupSize(m);
    if (flags & 8) x -= sz.w();            // TPM_RIGHTALIGN
    else if (flags & 4) x -= sz.w() / 2;   // TPM_CENTERALIGN
    if (flags & 0x20) y -= sz.h();         // TPM_BOTTOMALIGN
    else if (flags & 0x10) y -= sz.h() / 2;  // TPM_VCENTERALIGN
    g_mt.buttonDownSeen = (g_sys.mouseButtons & 3) == 0;
    openLevel(hmenu, x, y, 0, -1, -1);
    while (g_mt.active) {
        Msg msg;
        if (!getMessage(msg, true, true)) continue;
        if (msg.message == WM_QUIT) { g_sys.quitPosted = true; g_sys.quitCode = (int)msg.wParam; endTracking(); break; }
        if (msg.message == WM_KEYDOWN || msg.message == WM_SYSKEYDOWN || msg.message == WM_CHAR || msg.message == WM_KEYUP) continue;
        translateMessage(msg);
        dispatchMessage(msg);
        if (!emu::cpu->fault.empty()) break;
    }
    return (flags & 0x100) ? g_mt.result : (g_mt.result != 0);
}

// ---------------------------------------------------------------------------
// API
void registerMenuApi() {
    using emu::Call;
    auto U = [](const char* name, int argc, emu::ApiFn fn) { emu::defineApi("USER32.dll", name, argc, std::move(fn)); };
    U("LoadMenuA", 2, [](Call& c) -> uint32_t {
        auto res = loadResource(c.a(0), 4, c.a(1));
        if (res.empty()) { emu::log("LoadMenu: %s not found", resName(c.a(1)).c_str()); return 0; }
        return menuLoad(res);
    });
    U("LoadMenuIndirectA", 1, [](Call& c) -> uint32_t {
        std::vector<uint8_t> d(4096);
        g.rdbuf(c.a(0), d.data(), d.size());
        return menuLoad(d);
    });
    U("CreateMenu", 0, [](Call&) -> uint32_t { return menuCreate(false); });
    U("CreatePopupMenu", 0, [](Call&) -> uint32_t { return menuCreate(true); });
    U("DestroyMenu", 1, [](Call& c) -> uint32_t {
        std::function<void(uint16_t)> del = [&](uint16_t h) {
            Menu* m = menuGet(h);
            if (!m) return;
            for (auto& it : m->items) if (it.flags & MF_POPUP) del(it.popup);
            g_sys.menus.erase(h);
        };
        del((uint16_t)c.a(0));
        return 1;
    });
    U("GetMenu", 1, [](Call& c) -> uint32_t { Wnd* w = wndGet((uint16_t)c.a(0)); return w ? w->hmenu : 0; });
    U("SetMenu", 2, [](Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(0));
        if (!w) return 0;
        w->hmenu = (uint16_t)c.a(1);
        Rect old = w->cr;
        recalcClient(w);
        w->ncDirty = true;
        if (old.h() != w->cr.h()) {
            invalidateTree(w, w->wr);
            sendMessage(w->h, WM_SIZE, 0, ((uint32_t)w->cr.h() << 16) | (uint16_t)w->cr.w());
        }
        return 1;
    });
    U("DrawMenuBar", 1, [](Call& c) -> uint32_t { Wnd* w = wndGet((uint16_t)c.a(0)); if (w) w->ncDirty = true; return 1; });
    U("GetSubMenu", 2, [](Call& c) -> uint32_t {
        Menu* m = menuGet((uint16_t)c.a(0));
        uint32_t pos = c.a(1);
        if (!m || pos >= m->items.size() || !(m->items[pos].flags & MF_POPUP)) return 0;
        return m->items[pos].popup;
    });
    U("GetSystemMenu", 2, [](Call&) -> uint32_t { static uint16_t h = menuCreate(true); return h; });
    U("GetMenuItemCount", 1, [](Call& c) -> uint32_t { Menu* m = menuGet((uint16_t)c.a(0)); return m ? (uint32_t)m->items.size() : 0xffffffffu; });
    U("GetMenuItemID", 2, [](Call& c) -> uint32_t {
        Menu* m = menuGet((uint16_t)c.a(0));
        uint32_t pos = c.a(1);
        if (!m || pos >= m->items.size()) return 0xffffffffu;
        return (m->items[pos].flags & MF_POPUP) ? 0xffffffffu : m->items[pos].id;
    });
    U("GetMenuState", 3, [](Call& c) -> uint32_t {
        MenuItem* it = menuFindItem((uint16_t)c.a(0), c.a(1), (c.a(2) & MF_BYPOSITION) != 0);
        if (!it) return 0xffffffffu;
        uint32_t f = it->flags & 0xffff;
        if (it->flags & MF_POPUP) { Menu* sm = menuGet(it->popup); f = (f & 0xff) | ((sm ? (uint32_t)sm->items.size() : 0) << 8); }
        return f;
    });
    U("GetMenuStringA", 5, [](Call& c) -> uint32_t {
        MenuItem* it = menuFindItem((uint16_t)c.a(0), c.a(1), (c.a(4) & MF_BYPOSITION) != 0);
        if (!it) return 0;
        if (c.a(2)) g.wstr(c.a(2), it->text, c.a(3));
        return (uint32_t)it->text.size();
    });
    U("CheckMenuItem", 3, [](Call& c) -> uint32_t {
        MenuItem* it = menuFindItem((uint16_t)c.a(0), c.a(1), (c.a(2) & MF_BYPOSITION) != 0);
        if (!it) return 0xffffffffu;
        uint32_t old = it->flags & MF_CHECKED;
        it->flags = (it->flags & ~MF_CHECKED) | (c.a(2) & MF_CHECKED);
        return old;
    });
    U("CheckMenuRadioItem", 5, [](Call& c) -> uint32_t {
        bool byPos = (c.a(4) & MF_BYPOSITION) != 0;
        uint16_t hm = (uint16_t)c.a(0);
        for (uint32_t i = c.a(1); i <= c.a(2); i++) {
            MenuItem* it = menuFindItem(hm, i, byPos);
            if (it) it->flags = (it->flags & ~MF_CHECKED) | (i == c.a(3) ? MF_CHECKED : 0);
            if (i == 0xffffffffu) break;
        }
        return 1;
    });
    U("EnableMenuItem", 3, [](Call& c) -> uint32_t {
        MenuItem* it = menuFindItem((uint16_t)c.a(0), c.a(1), (c.a(2) & MF_BYPOSITION) != 0);
        if (!it) return 0xffffffffu;
        uint32_t old = it->flags & 3;
        it->flags = (it->flags & ~3u) | (c.a(2) & 3);
        return old;
    });
    auto setItem = [](MenuItem& it, uint32_t flags, uint32_t newId, uint32_t data) {
        it.flags = flags & ~(uint32_t)(MF_BYPOSITION | MF_END);
        if (flags & MF_POPUP) it.popup = (uint16_t)newId;
        else it.id = newId;
        it.text.clear();
        if (!(flags & (MF_SEPARATOR | MF_BITMAP | MF_OWNERDRAW))) it.text = g.str(data);
    };
    U("AppendMenuA", 4, [setItem](Call& c) -> uint32_t {
        Menu* m = menuGet((uint16_t)c.a(0));
        if (!m) return 0;
        MenuItem it;
        setItem(it, c.a(1), c.a(2), c.a(3));
        m->items.push_back(it);
        return 1;
    });
    U("InsertMenuA", 5, [setItem](Call& c) -> uint32_t {
        uint16_t hm = (uint16_t)c.a(0);
        uint32_t pos = c.a(1), flags = c.a(2);
        MenuItem it;
        setItem(it, flags, c.a(3), c.a(4));
        Menu* owner = nullptr;
        if (flags & MF_BYPOSITION) {
            Menu* m = menuGet(hm);
            if (!m) return 0;
            m->items.insert(m->items.begin() + std::min<size_t>(pos, m->items.size()), it);
            return 1;
        }
        MenuItem* at = menuFindItem(hm, pos, false, &owner);
        if (!at || !owner) { if (Menu* m = menuGet(hm)) { m->items.push_back(it); return 1; } return 0; }
        owner->items.insert(owner->items.begin() + (at - owner->items.data()), it);
        return 1;
    });
    U("ModifyMenuA", 5, [setItem](Call& c) -> uint32_t {
        MenuItem* it = menuFindItem((uint16_t)c.a(0), c.a(1), (c.a(2) & MF_BYPOSITION) != 0);
        if (!it) return 0;
        setItem(*it, c.a(2), c.a(3), c.a(4));
        return 1;
    });
    auto removeItem = [](Call& c, bool destroy) -> uint32_t {
        Menu* owner = nullptr;
        MenuItem* it = menuFindItem((uint16_t)c.a(0), c.a(1), (c.a(2) & MF_BYPOSITION) != 0, &owner);
        if (!it || !owner) return 0;
        if (destroy && (it->flags & MF_POPUP)) g_sys.menus.erase(it->popup);
        owner->items.erase(owner->items.begin() + (it - owner->items.data()));
        return 1;
    };
    U("DeleteMenu", 3, [removeItem](Call& c) { return removeItem(c, true); });
    U("RemoveMenu", 3, [removeItem](Call& c) { return removeItem(c, false); });
    U("TrackPopupMenu", 7, [](Call& c) -> uint32_t {
        return trackPopupMenu((uint16_t)c.a(0), c.a(1), c.i(2), c.i(3), (uint16_t)c.a(5));
    });
    U("TrackPopupMenuEx", 6, [](Call& c) -> uint32_t {
        return trackPopupMenu((uint16_t)c.a(0), c.a(1), c.i(2), c.i(3), (uint16_t)c.a(4));
    });
}

}  // namespace ui

// USER32 API: windows, classes, messages, painting, input, timers, strings, accelerators, rectangles.
#include <algorithm>
#include <cstring>

#include "host.h"
#include "ui.h"

namespace ui {

void registerMenuApi();
uint32_t sysColor(int i);
void defaultPaint(Wnd* w);

static WndClass* findClass(const std::string& name) {
    auto it = g_sys.classes.find(upper(name));
    return it == g_sys.classes.end() ? nullptr : it->second.get();
}

static std::string strOrAtom(uint32_t p) {
    if (p < 0x10000) return "#" + std::to_string(p);
    return g.str(p);
}

// MSG (Win32): hwnd, message, wParam, lParam, time, pt.x, pt.y
static void writeMsg(uint32_t p, const Msg& m) {
    g.wd(p, m.hwnd);
    g.wd(p + 4, m.message);
    g.wd(p + 8, m.wParam);
    g.wd(p + 12, m.lParam);
    g.wd(p + 16, m.time);
    g.wd(p + 20, (uint32_t)m.x);
    g.wd(p + 24, (uint32_t)m.y);
}
static Msg readMsg(uint32_t p) {
    Msg m;
    m.hwnd = (uint16_t)g.rd(p);
    m.message = g.rd(p + 4);
    m.wParam = g.rd(p + 8);
    m.lParam = g.rd(p + 12);
    m.time = g.rd(p + 16);
    m.x = (int32_t)g.rd(p + 20);
    m.y = (int32_t)g.rd(p + 24);
    return m;
}

// wsprintf-style formatting with 32-bit arguments read from guest memory at argp.
std::string guestFormat(const std::string& fmt, uint32_t argp) {
    std::string out;
    for (size_t i = 0; i < fmt.size(); i++) {
        char ch = fmt[i];
        if (ch != '%') { out.push_back(ch); continue; }
        i++;
        if (i >= fmt.size()) break;
        if (fmt[i] == '%') { out.push_back('%'); continue; }
        std::string spec = "%";
        while (i < fmt.size() && strchr("-+ #0", fmt[i])) spec.push_back(fmt[i++]);
        if (i < fmt.size() && fmt[i] == '*') { spec += std::to_string((int32_t)g.rd(argp)); argp += 4; i++; }
        while (i < fmt.size() && isdigit((unsigned char)fmt[i])) spec.push_back(fmt[i++]);
        if (i < fmt.size() && fmt[i] == '.') {
            spec.push_back(fmt[i++]);
            if (i < fmt.size() && fmt[i] == '*') { spec += std::to_string((int32_t)g.rd(argp)); argp += 4; i++; }
            while (i < fmt.size() && isdigit((unsigned char)fmt[i])) spec.push_back(fmt[i++]);
        }
        while (i < fmt.size() && (fmt[i] == 'l' || fmt[i] == 'h' || fmt[i] == 'L')) i++;
        char conv = i < fmt.size() ? fmt[i] : 'd';
        char tmp[1024];
        switch (conv) {
            case 'd': case 'i': snprintf(tmp, sizeof tmp, (spec + "d").c_str(), (int32_t)g.rd(argp)); argp += 4; out += tmp; break;
            case 'u': case 'x': case 'X': case 'o':
                snprintf(tmp, sizeof tmp, (spec + conv).c_str(), (unsigned)g.rd(argp)); argp += 4; out += tmp; break;
            case 'c': out.push_back((char)g.rd(argp)); argp += 4; break;
            case 's': case 'S': {
                std::string s = g.str(g.rd(argp));
                argp += 4;
                snprintf(tmp, sizeof tmp, (spec + "s").c_str(), s.c_str());
                out += tmp;
                break;
            }
            case 'p': snprintf(tmp, sizeof tmp, "%08X", g.rd(argp)); argp += 4; out += tmp; break;
            default: out.push_back(conv); break;
        }
    }
    return out;
}

struct Accel { uint16_t flags, key, id; };
static std::map<uint32_t, std::vector<Accel>> g_accels;

static void setScroll(Wnd* w, int bar, bool range, int a, int b, bool redraw, int* oldPos) {
    if (bar == 2) {  // SB_CTL
        if (range) sendMessage(w->h, UIM_SETSCROLL, 1, MAKELONG((uint32_t)a, (uint32_t)b));
        else *oldPos = (int)sendMessage(w->h, UIM_SETSCROLL, 0, (uint32_t)a);
        return;
    }
    ScrollInfo& si = bar == 1 ? w->vscroll : w->hscroll;
    if (range) { si.min = a; si.max = b; }
    else { if (oldPos) *oldPos = si.pos; si.pos = a; }
    si.pos = std::max(si.min, std::min(si.max, si.pos));
    if (redraw) w->ncDirty = true;
}

void updateWindow(uint16_t h) {
    Wnd* w = wndGet(h);
    if (!w || !isVisible(w)) return;
    if (w->ncDirty) sendMessage(h, WM_NCPAINT, 0, 0);
    w = wndGet(h);
    if (w && !w->invalid.empty()) sendMessage(h, WM_PAINT, 0, 0);
    w = wndGet(h);
    if (w && !w->invalid.empty()) { w->invalid = Region(); w->erase = false; }
    w = wndGet(h);
    if (!w) return;
    std::vector<uint16_t> kids = w->children;
    for (int i = (int)kids.size() - 1; i >= 0; i--) {
        Wnd* c = wndGet(kids[i]);
        if (c && isVisible(c) && (!c->invalid.empty() || c->ncDirty)) updateWindow(kids[i]);
    }
}

void registerUser32() {
    using emu::Call;
    auto U = [](const char* name, int argc, emu::ApiFn fn) { emu::defineApi("USER32.dll", name, argc, std::move(fn)); };

    // ---- classes and windows
    U("RegisterClassA", 1, [](Call& c) -> uint32_t {
        uint32_t p = c.a(0);
        auto cl = std::make_unique<WndClass>();
        cl->style = g.rd(p);
        cl->wndProc = g.rd(p + 4);
        cl->clsExtra = (int32_t)g.rd(p + 8);
        cl->wndExtra = (int32_t)g.rd(p + 12);
        cl->hInstance = g.rd(p + 16);
        cl->hIcon = (uint16_t)g.rd(p + 20);
        cl->hCursor = (uint16_t)g.rd(p + 24);
        cl->hbrBackground = (uint16_t)g.rd(p + 28);
        uint32_t menu = g.rd(p + 32);
        cl->menuName = menu ? strOrAtom(menu) : "";
        cl->name = strOrAtom(g.rd(p + 36));
        cl->extra.assign(std::max(0, cl->clsExtra), 0);
        std::string key = upper(cl->name);
        emu::log("RegisterClass %s proc %08X menu '%s'", cl->name.c_str(), cl->wndProc, cl->menuName.c_str());
        g_sys.classes[key] = std::move(cl);
        return 0xc000 + (uint32_t)g_sys.classes.size();
    });
    U("UnregisterClassA", 2, [](Call&) -> uint32_t { return 1; });
    U("GetClassInfoA", 3, [](Call& c) -> uint32_t {
        WndClass* cl = findClass(strOrAtom(c.a(1)));
        uint32_t p = c.a(2);
        if (!cl) return 0;
        g.wd(p, cl->style);
        g.wd(p + 4, cl->wndProc);
        g.wd(p + 8, (uint32_t)cl->clsExtra);
        g.wd(p + 12, (uint32_t)cl->wndExtra);
        g.wd(p + 16, cl->hInstance);
        g.wd(p + 20, cl->hIcon);
        g.wd(p + 24, cl->hCursor);
        g.wd(p + 28, cl->hbrBackground);
        g.wd(p + 32, 0);
        g.wd(p + 36, c.a(1));
        return 1;
    });
    U("CreateWindowExA", 12, [](Call& c) -> uint32_t {
        std::string cn = strOrAtom(c.a(1));
        std::string title = c.a(2) ? g.str(c.a(2)) : "";
        uint16_t h = createWindow(c.a(0), cn, title, c.a(3), c.i(4), c.i(5), c.i(6), c.i(7), (uint16_t)c.a(8), c.a(9), c.a(10), c.a(11));
        emu::log("CreateWindowEx(%s,'%s',%08X,%d,%d,%d,%d,parent %04X,menu/id %X) -> %04X", cn.c_str(), title.c_str(), c.a(3),
                 c.i(4), c.i(5), c.i(6), c.i(7), c.a(8), c.a(9), h);
        return h;
    });
    U("DestroyWindow", 1, [](Call& c) -> uint32_t { destroyWindow((uint16_t)c.a(0)); return 1; });
    U("IsWindow", 1, [](Call& c) -> uint32_t { return wndGet((uint16_t)c.a(0)) ? 1 : 0; });
    U("IsWindowVisible", 1, [](Call& c) -> uint32_t { Wnd* w = wndGet((uint16_t)c.a(0)); return w && isVisible(w); });
    U("IsWindowEnabled", 1, [](Call& c) -> uint32_t { Wnd* w = wndGet((uint16_t)c.a(0)); return w && !(w->style & WS_DISABLED); });
    U("IsZoomed", 1, [](Call& c) -> uint32_t { Wnd* w = wndGet((uint16_t)c.a(0)); return w && (w->style & WS_MAXIMIZE); });
    U("IsIconic", 1, [](Call&) -> uint32_t { return 0; });
    U("IsChild", 2, [](Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(1));
        while (w && (w->style & WS_CHILD)) { if (w->parent == (uint16_t)c.a(0)) return 1; w = wndGet(w->parent); }
        return 0;
    });
    U("ShowWindow", 2, [](Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(0));
        if (!w) return 0;
        bool was = (w->style & WS_VISIBLE) != 0;
        int cmd = c.i(1);
        if (cmd == 10 || cmd == 1) cmd = 5;  // SW_SHOWDEFAULT / SW_SHOWNORMAL
        showWindow(w, cmd);
        return was;
    });
    U("EnableWindow", 2, [](Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(0));
        if (!w) return 0;
        bool wasDisabled = (w->style & WS_DISABLED) != 0;
        bool en = c.a(1) != 0;
        if (en == wasDisabled) {
            if (en) w->style &= ~WS_DISABLED; else w->style |= WS_DISABLED;
            sendMessage(w->h, WM_ENABLE, en, 0);
            if ((w = wndGet((uint16_t)c.a(0)))) { invalidate(w, nullptr, true); w->ncDirty = true; }
            if (!en && g_sys.focus == c.a(0)) g_sys.focus = 0;
        }
        return wasDisabled;
    });
    U("MoveWindow", 6, [](Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(0));
        if (w) moveWindow(w, c.i(1), c.i(2), c.i(3), c.i(4), c.a(5) != 0);
        return 1;
    });
    U("SetWindowPos", 7, [](Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(0));
        uint32_t after = c.a(1);
        int x = c.i(2), y = c.i(3), cx = c.i(4), cy = c.i(5);
        uint32_t flags = c.a(6);
        if (!w) return 0;
        Wnd* p = (w->style & WS_CHILD) ? wndGet(w->parent) : nullptr;
        int ox = p ? p->cr.l : 0, oy = p ? p->cr.t : 0;
        if (flags & 2) { x = w->wr.l - ox; y = w->wr.t - oy; }  // SWP_NOMOVE
        if (flags & 1) { cx = w->wr.w(); cy = w->wr.h(); }      // SWP_NOSIZE
        moveWindow(w, x, y, cx, cy, true);
        if (!(flags & 4) && (after == 0 || after == 0xffffffffu)) bringToTop(w);  // SWP_NOZORDER; HWND_TOP/TOPMOST
        if (flags & 0x40) showWindow(w, (flags & 0x10) ? 8 : 5);  // SWP_SHOWWINDOW (SWP_NOACTIVATE)
        if (flags & 0x80) showWindow(w, 0);
        if (flags & 0x20) { w->ncDirty = true; recalcClient(w); }  // SWP_FRAMECHANGED
        return 1;
    });
    U("BringWindowToTop", 1, [](Call& c) -> uint32_t { Wnd* w = wndGet((uint16_t)c.a(0)); if (w) bringToTop(w); return 1; });
    U("GetWindowRect", 2, [](Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(0));
        if (!w) return 0;
        writeRect(c.a(1), w->wr);
        return 1;
    });
    U("GetClientRect", 2, [](Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(0));
        if (!w) return 0;
        writeRect(c.a(1), Rect(0, 0, w->cr.w(), w->cr.h()));
        return 1;
    });
    U("AdjustWindowRect", 3, [](Call& c) -> uint32_t {
        Rect r = readRect(c.a(0));
        uint32_t st = c.a(1);
        int b = (st & WS_THICKFRAME) ? 4 : (st & WS_DLGFRAME) ? 3 : (st & WS_BORDER) ? 1 : 0;
        int cap = ((st & WS_CAPTION) == WS_CAPTION) ? 19 : 0;
        writeRect(c.a(0), Rect(r.l - b, r.t - b - cap - (c.a(2) ? 19 : 0), r.r + b, r.b + b));
        return 1;
    });
    U("AdjustWindowRectEx", 4, [](Call& c) -> uint32_t {
        Rect r = readRect(c.a(0));
        uint32_t st = c.a(1);
        int b = (st & WS_THICKFRAME) ? 4 : ((st & WS_DLGFRAME) || (c.a(3) & 1)) ? 3 : (st & WS_BORDER) ? 1 : 0;
        if (c.a(3) & WS_EX_CLIENTEDGE) b += 2;
        int cap = ((st & WS_CAPTION) == WS_CAPTION) ? 19 : 0;
        writeRect(c.a(0), Rect(r.l - b, r.t - b - cap - (c.a(2) ? 19 : 0), r.r + b, r.b + b));
        return 1;
    });
    U("ClientToScreen", 2, [](Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(0));
        uint32_t p = c.a(1);
        if (w) { g.wd(p, (uint32_t)((int32_t)g.rd(p) + w->cr.l)); g.wd(p + 4, (uint32_t)((int32_t)g.rd(p + 4) + w->cr.t)); }
        return 1;
    });
    U("ScreenToClient", 2, [](Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(0));
        uint32_t p = c.a(1);
        if (w) { g.wd(p, (uint32_t)((int32_t)g.rd(p) - w->cr.l)); g.wd(p + 4, (uint32_t)((int32_t)g.rd(p + 4) - w->cr.t)); }
        return 1;
    });
    U("MapWindowPoints", 4, [](Call& c) -> uint32_t {
        Wnd* a = wndGet((uint16_t)c.a(0));
        Wnd* b = wndGet((uint16_t)c.a(1));
        int dx = (a ? a->cr.l : 0) - (b ? b->cr.l : 0), dy = (a ? a->cr.t : 0) - (b ? b->cr.t : 0);
        uint32_t p = c.a(2);
        for (uint32_t i = 0; i < c.a(3); i++) {
            g.wd(p + 8 * i, (uint32_t)((int32_t)g.rd(p + 8 * i) + dx));
            g.wd(p + 8 * i + 4, (uint32_t)((int32_t)g.rd(p + 8 * i + 4) + dy));
        }
        return MAKELONG((uint32_t)dx, (uint32_t)dy);
    });
    U("WindowFromPoint", 2, [](Call& c) -> uint32_t { int hit; return windowFromPoint(c.i(0), c.i(1), &hit); });
    U("ChildWindowFromPoint", 3, [](Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(0));
        if (!w) return 0;
        int x = c.i(1) + w->cr.l, y = c.i(2) + w->cr.t;
        for (uint16_t ch : w->children) { Wnd* cw = wndGet(ch); if (cw && isVisible(cw) && cw->wr.contains(x, y)) return ch; }
        return w->cr.contains(x, y) ? w->h : 0;
    });
    U("GetParent", 1, [](Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(0));
        return w ? ((w->style & WS_CHILD) ? w->parent : w->owner) : 0;
    });
    U("SetParent", 2, [](Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(0));
        Wnd* np = wndGet((uint16_t)c.a(1));
        if (!w || !np) return 0;
        uint16_t old = w->parent;
        if (Wnd* op = wndGet(old)) op->children.erase(std::remove(op->children.begin(), op->children.end(), w->h), op->children.end());
        w->parent = np->h;
        np->children.insert(np->children.begin(), w->h);
        return old;
    });
    U("GetWindow", 2, [](Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(0));
        if (!w) return 0;
        Wnd* p = wndGet(w->parent);
        auto& sib = p ? p->children : w->children;
        auto it = std::find(sib.begin(), sib.end(), w->h);
        switch (c.a(1)) {
            case 0: return p && !sib.empty() ? sib.front() : 0;                         // GW_HWNDFIRST
            case 1: return p && !sib.empty() ? sib.back() : 0;                          // GW_HWNDLAST
            case 2: return (p && it != sib.end() && it + 1 != sib.end()) ? *(it + 1) : 0;  // GW_HWNDNEXT
            case 3: return (p && it != sib.end() && it != sib.begin()) ? *(it - 1) : 0;    // GW_HWNDPREV
            case 4: return w->owner;
            case 5: return w->children.empty() ? 0 : w->children.front();              // GW_CHILD
        }
        return 0;
    });
    U("GetTopWindow", 1, [](Call& c) -> uint32_t {
        Wnd* w = c.a(0) ? wndGet((uint16_t)c.a(0)) : wndGet(g_sys.desktop);
        return (w && !w->children.empty()) ? w->children.front() : 0;
    });
    U("GetDesktopWindow", 0, [](Call&) -> uint32_t { return g_sys.desktop; });
    U("FindWindowA", 2, [](Call& c) -> uint32_t {
        std::string cls = c.a(0) ? upper(strOrAtom(c.a(0))) : "", title = c.a(1) ? g.str(c.a(1)) : "";
        Wnd* desk = wndGet(g_sys.desktop);
        if (!desk) return 0;
        for (uint16_t h : desk->children) {
            Wnd* w = wndGet(h);
            if (!w) continue;
            if (!cls.empty() && (!w->cls || upper(w->cls->name) != cls)) continue;
            if (c.a(1) && w->text != title) continue;
            return h;
        }
        return 0;
    });
    U("EnumWindows", 2, [](Call& c) -> uint32_t {
        Wnd* desk = wndGet(g_sys.desktop);
        std::vector<uint16_t> list = desk ? desk->children : std::vector<uint16_t>();
        for (uint16_t h : list) {
            if (!wndGet(h)) continue;
            if (!g.call(c.a(0), {h, c.a(1)})) break;
        }
        return 1;
    });
    U("EnumChildWindows", 3, [](Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(0));
        std::vector<uint16_t> list = w ? w->children : std::vector<uint16_t>();
        for (uint16_t h : list) {
            if (!wndGet(h)) continue;
            if (!g.call(c.a(1), {h, c.a(2)})) break;
        }
        return 1;
    });
    U("GetClassNameA", 3, [](Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(0));
        if (!w || !w->cls) return 0;
        return (uint32_t)g.wstr(c.a(1), w->cls->name, c.a(2));
    });

    // ---- window text, longs and properties
    U("SetWindowTextA", 2, [](Call& c) -> uint32_t {
        uint16_t h = (uint16_t)c.a(0);
        sendMessage(h, WM_SETTEXT, 0, c.a(1));
        if (Wnd* w = wndGet(h)) { w->ncDirty = true; if (w->style & WS_CHILD) invalidate(w, nullptr, true); }
        return 1;
    });
    U("GetWindowTextA", 3, [](Call& c) -> uint32_t { return sendMessage((uint16_t)c.a(0), WM_GETTEXT, c.a(2), c.a(1)); });
    U("GetWindowTextLengthA", 1, [](Call& c) -> uint32_t { return sendMessage((uint16_t)c.a(0), WM_GETTEXTLENGTH, 0, 0); });
    U("GetWindowLongA", 2, [](Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(0));
        int idx = c.i(1);
        if (!w) return 0;
        if (w->isDialog && (idx == 0 || idx == 4 || idx == 8)) return idx == 0 ? w->dlgMsgResult : idx == 4 ? w->dlgProc : w->dlgUser;
        if (idx >= 0 && idx + 4 <= (int)w->extra.size()) {
            uint32_t v;
            memcpy(&v, &w->extra[idx], 4);
            return v;
        }
        switch (idx) {
            case -4: return w->wndProc;
            case -6: return w->hInstance;
            case -8: return (w->style & WS_CHILD) ? w->parent : w->owner;
            case -12: return w->id;
            case -16: return w->style;
            case -20: return w->exStyle;
            case -21: return w->userData;
        }
        return 0;
    });
    U("SetWindowLongA", 3, [](Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(0));
        int idx = c.i(1);
        uint32_t v = c.a(2);
        if (!w) return 0;
        uint32_t old = 0;
        if (w->isDialog && (idx == 0 || idx == 4 || idx == 8)) {
            uint32_t& f = idx == 0 ? w->dlgMsgResult : idx == 4 ? w->dlgProc : w->dlgUser;
            old = f;
            f = v;
            return old;
        }
        if (idx >= 0 && idx + 4 <= (int)w->extra.size()) {
            memcpy(&old, &w->extra[idx], 4);
            memcpy(&w->extra[idx], &v, 4);
        } else if (idx == -4) { old = w->wndProc; w->wndProc = v; }
        else if (idx == -12) { old = w->id; w->id = v; }
        else if (idx == -16) { old = w->style; w->style = v; w->ncDirty = true; recalcClient(w); }
        else if (idx == -20) { old = w->exStyle; w->exStyle = v; recalcClient(w); }
        else if (idx == -21) { old = w->userData; w->userData = v; }
        return old;
    });
    U("GetWindowWord", 2, [](Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(0));
        int idx = c.i(1);
        if (!w || idx < 0 || idx + 2 > (int)w->extra.size()) return 0;
        return (uint32_t)(w->extra[idx] | (w->extra[idx + 1] << 8));
    });
    U("SetWindowWord", 3, [](Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(0));
        int idx = c.i(1);
        if (!w || idx < 0 || idx + 2 > (int)w->extra.size()) return 0;
        uint32_t old = w->extra[idx] | (w->extra[idx + 1] << 8);
        w->extra[idx] = (uint8_t)c.a(2);
        w->extra[idx + 1] = (uint8_t)(c.a(2) >> 8);
        return old;
    });
    U("GetClassLongA", 2, [](Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(0));
        if (!w || !w->cls) return 0;
        switch (c.i(1)) {
            case -10: return w->cls->hbrBackground;
            case -12: return w->cls->hCursor;
            case -14: return w->cls->hIcon;
            case -24: return w->cls->wndProc;
            case -26: return w->cls->style;
        }
        return 0;
    });
    U("SetClassLongA", 3, [](Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(0));
        if (!w || !w->cls) return 0;
        WndClass* cl = w->cls;
        uint32_t v = c.a(2), old = 0;
        switch (c.i(1)) {
            case -10: old = cl->hbrBackground; cl->hbrBackground = (uint16_t)v; break;
            case -12: old = cl->hCursor; cl->hCursor = (uint16_t)v; break;
            case -14: old = cl->hIcon; cl->hIcon = (uint16_t)v; break;
            case -24: old = cl->wndProc; cl->wndProc = v; break;
            case -26: old = cl->style; cl->style = v; break;
        }
        return old;
    });
    U("SetPropA", 3, [](Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(0));
        if (!w) return 0;
        w->props[upper(strOrAtom(c.a(1)))] = c.a(2);
        return 1;
    });
    U("GetPropA", 2, [](Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(0));
        if (!w) return 0;
        auto it = w->props.find(upper(strOrAtom(c.a(1))));
        return it == w->props.end() ? 0 : it->second;
    });
    U("RemovePropA", 2, [](Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(0));
        if (!w) return 0;
        auto it = w->props.find(upper(strOrAtom(c.a(1))));
        if (it == w->props.end()) return 0;
        uint32_t v = it->second;
        w->props.erase(it);
        return v;
    });

    // ---- messages
    U("DefWindowProcA", 4, [](Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(0));
        return w ? defWindowProc(w, c.a(1), c.a(2), c.a(3)) : 0;
    });
    U("CallWindowProcA", 5, [](Call& c) -> uint32_t { return callWndProc(c.a(0), (uint16_t)c.a(1), c.a(2), c.a(3), c.a(4)); });
    U("SendMessageA", 4, [](Call& c) -> uint32_t {
        if (c.a(0) == 0xffff) {  // HWND_BROADCAST
            Wnd* desk = wndGet(g_sys.desktop);
            std::vector<uint16_t> list = desk ? desk->children : std::vector<uint16_t>();
            for (uint16_t h : list) sendMessage(h, c.a(1), c.a(2), c.a(3));
            return 1;
        }
        return sendMessage((uint16_t)c.a(0), c.a(1), c.a(2), c.a(3));
    });
    U("PostMessageA", 4, [](Call& c) -> uint32_t {
        if (c.a(0) && !wndGet((uint16_t)c.a(0)) && c.a(0) != 0xffff) return 0;
        postMessage((uint16_t)c.a(0), c.a(1), c.a(2), c.a(3));
        return 1;
    });
    U("PostQuitMessage", 1, [](Call& c) -> uint32_t { g_sys.quitPosted = true; g_sys.quitCode = c.i(0); return 0; });
    U("GetMessageA", 4, [](Call& c) -> uint32_t {
        Msg m;
        getMessage(m, true, true, (uint16_t)c.a(1), c.a(2), c.a(3));
        writeMsg(c.a(0), m);
        return m.message != WM_QUIT;
    });
    U("PeekMessageA", 5, [](Call& c) -> uint32_t {
        Msg m;
        bool got = getMessage(m, (c.a(4) & 1) != 0, false, (uint16_t)c.a(1), c.a(2), c.a(3));
        if (got) writeMsg(c.a(0), m);
        // The game polls in a tight loop while idle; give the CPU back now and then, as Windows would.
        static int empty = 0;
        if (got) empty = 0;
        else if (++empty >= 64) { empty = 0; pumpHost(1); }
        return got;
    });
    U("WaitMessage", 0, [](Call&) -> uint32_t {
        Msg m;
        uint64_t until = nowMs() + 50;
        while (!getMessage(m, false, false) && nowMs() < until) pumpHost(5);
        return 1;
    });
    U("TranslateMessage", 1, [](Call& c) -> uint32_t { translateMessage(readMsg(c.a(0))); return 1; });
    U("DispatchMessageA", 1, [](Call& c) -> uint32_t {
        Msg m = readMsg(c.a(0));
        if (emu::g_trace) emu::log("  msg %04x hwnd %04x wp %08x lp %08x", m.message, m.hwnd, m.wParam, m.lParam);
        return dispatchMessage(m);
    });
    U("GetMessageTime", 0, [](Call&) -> uint32_t { return nowMs(); });
    U("GetMessagePos", 0, [](Call&) -> uint32_t { return MAKELONG((uint32_t)g_sys.mouseX, (uint32_t)g_sys.mouseY); });
    U("InSendMessage", 0, [](Call&) -> uint32_t { return 0; });
    U("RegisterWindowMessageA", 1, [](Call& c) -> uint32_t {
        static std::map<std::string, uint32_t> msgs;
        std::string n = upper(g.str(c.a(0)));
        auto it = msgs.find(n);
        if (it != msgs.end()) return it->second;
        uint32_t id = 0xc100 + (uint32_t)msgs.size();
        msgs[n] = id;
        return id;
    });

    // ---- painting
    U("BeginPaint", 2, [](Call& c) -> uint32_t {
        uint16_t h = (uint16_t)c.a(0);
        uint32_t ps = c.a(1);
        Wnd* w = wndGet(h);
        if (!w) return 0;
        if (w->ncDirty) { sendMessage(h, WM_NCPAINT, 1, 0); w = wndGet(h); if (!w) return 0; }
        uint16_t hdc = dcCreateForWindow(h, true, true);
        DC* dc = dcGet(hdc);
        Region inv = w->invalid;
        dc->hasPaintRgn = true;
        dc->paintRgn = inv.offset(w->cr.l, w->cr.t);
        bool erase = w->erase;
        w->invalid = Region();
        w->erase = false;
        g_sys.caretHide++;
        if (erase) erase = !sendMessage(h, WM_ERASEBKGND, hdc, 0);
        Rect b = inv.bounds();
        g.wd(ps, hdc);
        g.wd(ps + 4, erase);
        writeRect(ps + 8, b);
        g.wd(ps + 24, 0);
        g.wd(ps + 28, 0);
        return hdc;
    });
    U("EndPaint", 2, [](Call& c) -> uint32_t {
        dcRelease((uint16_t)g.rd(c.a(1)));
        if (g_sys.caretHide > 0) g_sys.caretHide--;
        return 1;
    });
    U("GetDC", 1, [](Call& c) -> uint32_t { return dcCreateForWindow((uint16_t)c.a(0), true, false); });
    U("GetDCEx", 3, [](Call& c) -> uint32_t { return dcCreateForWindow((uint16_t)c.a(0), !(c.a(2) & 1), false); });
    U("GetWindowDC", 1, [](Call& c) -> uint32_t { return dcCreateForWindow((uint16_t)c.a(0), false, false); });
    U("ReleaseDC", 2, [](Call& c) -> uint32_t { dcRelease((uint16_t)c.a(1)); return 1; });
    U("UpdateWindow", 1, [](Call& c) -> uint32_t { updateWindow((uint16_t)c.a(0)); return 1; });
    U("InvalidateRect", 3, [](Call& c) -> uint32_t {
        uint16_t h = (uint16_t)c.a(0);
        uint32_t prc = c.a(1);
        bool erase = c.a(2) != 0;
        if (!h) { redrawAll(); return 1; }
        Wnd* w = wndGet(h);
        if (!w) return 0;
        Rect r;
        if (prc) r = readRect(prc);
        invalidate(w, prc ? &r : nullptr, erase);
        Rect scr = prc ? r.offset(w->cr.l, w->cr.t).inter(w->cr) : w->cr;
        for (uint16_t ch : w->children) invalidateTree(wndGet(ch), scr);
        return 1;
    });
    U("InvalidateRgn", 3, [](Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(0));
        if (!w) return 0;
        GdiObj* r = gdiGet((uint16_t)c.a(1), GdiType::Region);
        if (!r) { invalidate(w, nullptr, c.a(2) != 0); return 1; }
        for (auto& rc : r->rgn.rects) invalidate(w, &rc, c.a(2) != 0);
        return 1;
    });
    U("ValidateRect", 2, [](Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(0));
        if (!w) return 0;
        if (!c.a(1)) { w->invalid = Region(); w->erase = false; }
        else w->invalid = w->invalid.subtract(readRect(c.a(1)));
        return 1;
    });
    U("GetUpdateRect", 3, [](Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(0));
        if (!w) return 0;
        Rect b = w->invalid.bounds();
        if (c.a(1)) writeRect(c.a(1), b);
        return !b.empty();
    });
    U("RedrawWindow", 4, [](Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(0));
        if (!w) { redrawAll(); return 1; }
        uint32_t flags = c.a(3);
        if (flags & 1) {  // RDW_INVALIDATE
            Rect r;
            if (c.a(1)) r = readRect(c.a(1));
            invalidate(w, c.a(1) ? &r : nullptr, (flags & 4) != 0);
            if (flags & 0x80) for (uint16_t ch : w->children) invalidateTree(wndGet(ch), w->cr);  // RDW_ALLCHILDREN
            if (flags & 0x400) w->ncDirty = true;  // RDW_FRAME
        }
        if (flags & 0x100) updateWindow(w->h);  // RDW_UPDATENOW
        return 1;
    });
    U("ScrollWindow", 5, [](Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(0));
        int dx = c.i(1), dy = c.i(2);
        if (!w) return 0;
        Rect cl(0, 0, w->cr.w(), w->cr.h());
        Rect sr = c.a(3) ? readRect(c.a(3)) : cl;
        Rect clip = c.a(4) ? readRect(c.a(4)) : cl;
        uint16_t hdc = dcCreateForWindow(w->h, true, false);
        scrollDC(dcGet(hdc), dx, dy, sr, clip);
        dcRelease(hdc);
        Region exposed = Region(sr.inter(clip)).subtract(sr.offset(dx, dy));
        for (auto& r : exposed.rects) invalidate(w, &r, true);
        for (uint16_t ch : w->children) {
            Wnd* cw = wndGet(ch);
            if (cw) moveWindow(cw, cw->wr.l - w->cr.l + dx, cw->wr.t - w->cr.t + dy, cw->wr.w(), cw->wr.h(), true);
        }
        return 1;
    });
    U("FillRect", 3, [](Call& c) -> uint32_t {
        DC* dc = dcGet((uint16_t)c.a(0));
        if (dc) fillRectDC(dc, readRect(c.a(1)), c.a(2));
        return 1;
    });
    U("FrameRect", 3, [](Call& c) -> uint32_t {
        DC* dc = dcGet((uint16_t)c.a(0));
        Rect r = readRect(c.a(1));
        if (dc && !r.empty()) {
            fillRectDC(dc, Rect(r.l, r.t, r.r, r.t + 1), c.a(2));
            fillRectDC(dc, Rect(r.l, r.b - 1, r.r, r.b), c.a(2));
            fillRectDC(dc, Rect(r.l, r.t, r.l + 1, r.b), c.a(2));
            fillRectDC(dc, Rect(r.r - 1, r.t, r.r, r.b), c.a(2));
        }
        return 1;
    });
    U("InvertRect", 2, [](Call& c) -> uint32_t {
        DC* dc = dcGet((uint16_t)c.a(0));
        if (dc) invertRectDC(dc, readRect(c.a(1)));
        return 1;
    });
    U("DrawFocusRect", 2, [](Call& c) -> uint32_t {
        DC* dc = dcGet((uint16_t)c.a(0));
        Rect r = readRect(c.a(1));
        if (!dc) return 0;
        for (int x = r.l; x < r.r; x += 2) { invertRectDC(dc, Rect(x, r.t, x + 1, r.t + 1)); invertRectDC(dc, Rect(x, r.b - 1, x + 1, r.b)); }
        for (int y = r.t + 2; y < r.b - 1; y += 2) { invertRectDC(dc, Rect(r.l, y, r.l + 1, y + 1)); invertRectDC(dc, Rect(r.r - 1, y, r.r, y + 1)); }
        return 1;
    });
    U("DrawTextA", 5, [](Call& c) -> uint32_t {
        DC* dc = dcGet((uint16_t)c.a(0));
        if (!dc) return 0;
        std::string s = g.strn(c.a(1), c.i(2));
        uint32_t prc = c.a(3), fmt = c.a(4);
        Rect rc = readRect(prc);
        int h = drawTextDC(dc, s, rc, fmt);
        if (fmt & 0x400) {  // DT_CALCRECT
            FontInst* f = dcFont(dc);
            int maxw = 0;
            if (fmt & 0x10) maxw = rc.w();
            else {
                std::string cur;
                for (char ch : s) { if (ch == '\n' || ch == '\r') { maxw = std::max(maxw, f->textWidth(cur)); cur.clear(); } else if (ch != '&') cur.push_back(ch); }
                maxw = std::max(maxw, f->textWidth(cur));
            }
            rc.r = rc.l + maxw;
            rc.b = rc.t + h;
            writeRect(prc, rc);
        }
        return (uint32_t)h;
    });
    U("GetSysColor", 1, [](Call& c) -> uint32_t { return sysColor(c.i(0)); });
    U("GetSysColorBrush", 1, [](Call& c) -> uint32_t { return (uint32_t)c.i(0) + 1; });
    U("LockWindowUpdate", 1, [](Call&) -> uint32_t { return 1; });

    // ---- focus, activation, capture, input
    U("SetFocus", 1, [](Call& c) -> uint32_t { uint16_t old = g_sys.focus; setFocus((uint16_t)c.a(0)); return old; });
    U("GetFocus", 0, [](Call&) -> uint32_t { return g_sys.focus; });
    U("GetActiveWindow", 0, [](Call&) -> uint32_t { return g_sys.active; });
    U("GetForegroundWindow", 0, [](Call&) -> uint32_t { return g_sys.active; });
    U("SetActiveWindow", 1, [](Call& c) -> uint32_t {
        uint16_t old = g_sys.active;
        if (Wnd* w = wndGet((uint16_t)c.a(0))) { bringToTop(topLevel(w)); setActive(topLevel(w)->h); }
        return old;
    });
    U("SetForegroundWindow", 1, [](Call& c) -> uint32_t {
        if (Wnd* w = wndGet((uint16_t)c.a(0))) { bringToTop(topLevel(w)); setActive(topLevel(w)->h); }
        return 1;
    });
    U("SetCapture", 1, [](Call& c) -> uint32_t { uint16_t old = g_sys.capture; g_sys.capture = (uint16_t)c.a(0); return old; });
    U("ReleaseCapture", 0, [](Call&) -> uint32_t { g_sys.capture = 0; return 1; });
    U("GetCapture", 0, [](Call&) -> uint32_t { return g_sys.capture; });
    U("GetKeyState", 1, [](Call& c) -> uint32_t {
        int vk = c.i(0) & 0xff;
        uint32_t v = 0;
        if (vk == 1) v = (g_sys.mouseButtons & 1) ? 0x8000 : 0;
        else if (vk == 2) v = (g_sys.mouseButtons & 2) ? 0x8000 : 0;
        else v = g_sys.keyState[vk] ? 0x8000 : 0;
        if (g_sys.keyToggle[vk]) v |= 1;
        return v ? (uint32_t)(int16_t)(v | (v & 0x8000 ? 0xff80 : 0)) : 0;
    });
    U("GetAsyncKeyState", 1, [](Call& c) -> uint32_t {
        pumpHost(0);
        int vk = c.i(0) & 0xff;
        bool down = vk == 1 ? (g_sys.mouseButtons & 1) : vk == 2 ? (g_sys.mouseButtons & 2) : g_sys.keyState[vk];
        return down ? 0xffff8000u : 0;
    });
    U("GetKeyboardState", 1, [](Call& c) -> uint32_t {
        for (int i = 0; i < 256; i++) g.wb(c.a(0) + i, (uint8_t)((g_sys.keyState[i] ? 0x80 : 0) | (g_sys.keyToggle[i] ? 1 : 0)));
        return 1;
    });
    U("GetCursorPos", 1, [](Call& c) -> uint32_t {
        g.wd(c.a(0), (uint32_t)g_sys.mouseX);
        g.wd(c.a(0) + 4, (uint32_t)g_sys.mouseY);
        return 1;
    });
    U("SetCursorPos", 2, [](Call& c) -> uint32_t {
        g_sys.mouseX = std::max(0, std::min(Sys::W - 1, c.i(0)));
        g_sys.mouseY = std::max(0, std::min(Sys::H - 1, c.i(1)));
        return 1;
    });
    U("ClipCursor", 1, [](Call&) -> uint32_t { return 1; });
    U("SetCursor", 1, [](Call& c) -> uint32_t { uint16_t old = g_sys.cursor; g_sys.cursor = (uint16_t)c.a(0); return old; });
    U("GetCursor", 0, [](Call&) -> uint32_t { return g_sys.cursor; });
    U("ShowCursor", 1, [](Call& c) -> uint32_t { g_sys.cursorShow += c.a(0) ? 1 : -1; return (uint32_t)g_sys.cursorShow; });
    U("LoadCursorA", 2, [](Call& c) -> uint32_t {
        uint32_t inst = c.a(0), name = c.a(1);
        if (!inst) return name == 32512 ? 0 : (uint32_t)(0x3000 + (name & 0xfff));  // system cursors: drawn as the arrow
        return loadCursorResource(inst, name);
    });
    U("LoadIconA", 2, [](Call&) -> uint32_t { return 0x3100; });
    U("DestroyCursor", 1, [](Call&) -> uint32_t { return 1; });
    U("DestroyIcon", 1, [](Call&) -> uint32_t { return 1; });
    U("DrawIcon", 4, [](Call&) -> uint32_t { return 1; });
    U("MessageBeep", 1, [](Call&) -> uint32_t { return 1; });
    U("CreateCaret", 4, [](Call& c) -> uint32_t {
        g_sys.caretWnd = (uint16_t)c.a(0);
        g_sys.caretW = c.i(2) ? c.i(2) : 1;
        g_sys.caretH = c.i(3) ? c.i(3) : 16;
        g_sys.caretHide = 1;
        return 1;
    });
    U("DestroyCaret", 0, [](Call&) -> uint32_t { g_sys.caretWnd = 0; g_sys.caretHide = 1; return 1; });
    U("SetCaretPos", 2, [](Call& c) -> uint32_t { g_sys.caretX = c.i(0); g_sys.caretY = c.i(1); return 1; });
    U("HideCaret", 1, [](Call&) -> uint32_t { g_sys.caretHide++; return 1; });
    U("ShowCaret", 1, [](Call&) -> uint32_t { if (g_sys.caretHide > 0) g_sys.caretHide--; return 1; });

    // ---- timers
    U("SetTimer", 4, [](Call& c) -> uint32_t {
        uint16_t h = (uint16_t)c.a(0);
        uint32_t id = c.a(1), ms = c.a(2), proc = c.a(3);
        if (!h) {
            id = 1;
            for (auto& t : g_sys.timers) if (!t.hwnd && t.id >= id) id = t.id + 1;
        }
        for (auto& t : g_sys.timers)
            if (t.hwnd == h && t.id == id) { t.interval = ms; t.proc = proc; t.next = nowMs() + ms; return id ? id : 1; }
        g_sys.timers.push_back({h, id, ms, proc, nowMs() + ms});
        return id ? id : 1;
    });
    U("KillTimer", 2, [](Call& c) -> uint32_t {
        uint16_t h = (uint16_t)c.a(0);
        uint32_t id = c.a(1);
        size_t n = g_sys.timers.size();
        g_sys.timers.erase(std::remove_if(g_sys.timers.begin(), g_sys.timers.end(), [&](const Timer& t) { return t.hwnd == h && t.id == id; }),
                           g_sys.timers.end());
        return n != g_sys.timers.size();
    });

    // ---- scroll bars
    U("SetScrollPos", 4, [](Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(0));
        if (!w) return 0;
        int old = 0;
        setScroll(w, c.i(1), false, c.i(2), 0, c.a(3) != 0, &old);
        return (uint32_t)old;
    });
    U("SetScrollRange", 5, [](Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(0));
        if (!w) return 0;
        setScroll(w, c.i(1), true, c.i(2), c.i(3), c.a(4) != 0, nullptr);
        return 1;
    });
    U("GetScrollPos", 2, [](Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(0));
        if (!w) return 0;
        if (c.i(1) == 2) return sendMessage(w->h, UIM_GETSCROLL, 0, 0);
        return (uint32_t)(c.i(1) == 1 ? w->vscroll.pos : w->hscroll.pos);
    });
    U("GetScrollRange", 3, [](Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(0));
        if (!w) return 0;
        int mn, mx;
        if (c.i(1) == 2) { mn = (int)sendMessage(w->h, UIM_GETSCROLL, 1, 0); mx = (int)sendMessage(w->h, UIM_GETSCROLL, 2, 0); }
        else { ScrollInfo& si = c.i(1) == 1 ? w->vscroll : w->hscroll; mn = si.min; mx = si.max; }
        g.wd(c.a(2), (uint32_t)mn);
        g.wd(c.a(3), (uint32_t)mx);
        return 1;
    });
    U("ShowScrollBar", 3, [](Call& c) -> uint32_t {
        Wnd* w = wndGet((uint16_t)c.a(0));
        if (!w) return 0;
        uint32_t bit = c.i(1) == 1 ? WS_VSCROLL : c.i(1) == 0 ? WS_HSCROLL : WS_VSCROLL | WS_HSCROLL;
        if (c.a(2)) w->style |= bit; else w->style &= ~bit;
        recalcClient(w);
        w->ncDirty = true;
        return 1;
    });

    // ---- resources: strings and accelerators
    U("LoadStringA", 4, [](Call& c) -> uint32_t {
        uint32_t id = c.a(1), buf = c.a(2);
        int max = c.i(3);
        auto blk = loadResource(c.a(0), 6, (id >> 4) + 1);
        if (blk.empty()) { if (max > 0) g.wb(buf, 0); return 0; }
        size_t p = 0;
        std::string s;
        for (uint32_t i = 0; i <= (id & 15) && p + 2 <= blk.size(); i++) {
            uint16_t n = blk[p] | (blk[p + 1] << 8);
            p += 2;
            if (i == (id & 15)) for (uint16_t k = 0; k < n && p + 2 * k + 1 < blk.size(); k++) {
                uint16_t ch = blk[p + 2 * k] | (blk[p + 2 * k + 1] << 8);
                s.push_back(ch < 256 ? (char)ch : '?');
            }
            p += 2 * n;
        }
        if (max <= 0) return 0;
        return (uint32_t)g.wstr(buf, s, (size_t)max);
    });
    U("LoadAcceleratorsA", 2, [](Call& c) -> uint32_t {
        auto d = loadResource(c.a(0), 9, c.a(1));
        if (d.empty()) return 0;
        std::vector<Accel> v;
        for (size_t i = 0; i + 8 <= d.size(); i += 8) {
            Accel ac{(uint16_t)(d[i] | (d[i + 1] << 8)), (uint16_t)(d[i + 2] | (d[i + 3] << 8)), (uint16_t)(d[i + 4] | (d[i + 5] << 8))};
            v.push_back(ac);
            if (ac.flags & 0x80) break;
        }
        uint32_t h = 0x3800 + (uint32_t)g_accels.size() * 4;
        g_accels[h] = v;
        return h;
    });
    U("TranslateAcceleratorA", 3, [](Call& c) -> uint32_t {
        uint16_t hwnd = (uint16_t)c.a(0);
        auto it = g_accels.find(c.a(1));
        if (it == g_accels.end()) return 0;
        Msg m = readMsg(c.a(2));
        bool shift = g_sys.keyState[0x10], ctrl = g_sys.keyState[0x11], alt = g_sys.keyState[0x12];
        for (auto& ac : it->second) {
            bool virt = ac.flags & 1;
            bool hit = false;
            if (virt && (m.message == WM_KEYDOWN || m.message == WM_SYSKEYDOWN)) {
                hit = m.wParam == ac.key && ((ac.flags & 4) != 0) == shift && ((ac.flags & 8) != 0) == ctrl &&
                      ((ac.flags & 0x10) != 0) == (alt || m.message == WM_SYSKEYDOWN);
            } else if (!virt && (m.message == WM_CHAR || m.message == WM_SYSCHAR)) {
                hit = m.wParam == ac.key;
            }
            if (hit) {
                Wnd* w = wndGet(hwnd);
                if (w && !isEnabledDeep(w)) return 0;
                if (w && w->hmenu) {
                    sendMessage(hwnd, WM_INITMENU, w->hmenu, 0);
                    MenuItem* mi = menuFindItem(w->hmenu, ac.id, false);
                    if (mi && (mi->flags & 3)) return 1;  // disabled menu command
                }
                sendMessage(hwnd, WM_COMMAND, MAKELONG(ac.id, 1), 0);
                return 1;
            }
        }
        return 0;
    });
    U("DestroyAcceleratorTable", 1, [](Call&) -> uint32_t { return 1; });

    // ---- metrics
    U("GetSystemMetrics", 1, [](Call& c) -> uint32_t {
        switch (c.i(0)) {
            case 0: return Sys::W;      // SM_CXSCREEN
            case 1: return Sys::H;
            case 2: return 16;          // SM_CXVSCROLL
            case 3: return 16;
            case 4: return 19;          // SM_CYCAPTION
            case 5: return 1;           // SM_CXBORDER
            case 6: return 1;
            case 7: return 3;           // SM_CXDLGFRAME
            case 8: return 3;
            case 9: return 16;
            case 10: return 16;
            case 11: return 32;         // SM_CXICON
            case 12: return 32;
            case 13: return 32;         // SM_CXCURSOR
            case 14: return 32;
            case 15: return 19;         // SM_CYMENU
            case 16: return Sys::W;     // SM_CXFULLSCREEN
            case 17: return Sys::H - 19;
            case 19: return 1;          // SM_MOUSEPRESENT
            case 20: return 16;
            case 21: return 16;
            case 28: return 112;        // SM_CXMIN
            case 29: return 27;
            case 30: return 16;         // SM_CXSIZE
            case 31: return 18;
            case 32: return 4;          // SM_CXFRAME
            case 33: return 4;
            case 34: return 112;
            case 35: return 27;
            case 36: return 4;          // SM_CXDOUBLECLK
            case 37: return 4;
            case 43: return 2;          // SM_CMOUSEBUTTONS
            case 49: return 16;         // SM_CXSMICON
            case 50: return 16;
            case 61: return Sys::W;     // SM_CXMAXIMIZED
            case 62: return Sys::H;
            case 67: return 0;          // SM_CLEANBOOT
        }
        return 0;
    });
    U("SystemParametersInfoA", 4, [](Call& c) -> uint32_t {
        if (c.a(0) == 0x30 && c.a(2)) { writeRect(c.a(2), Rect(0, 0, Sys::W, Sys::H)); return 1; }  // SPI_GETWORKAREA
        if (c.a(2)) g.wd(c.a(2), 0);
        return 1;
    });

    // ---- rectangles
    U("SetRect", 5, [](Call& c) -> uint32_t { writeRect(c.a(0), Rect(c.i(1), c.i(2), c.i(3), c.i(4))); return 1; });
    U("SetRectEmpty", 1, [](Call& c) -> uint32_t { writeRect(c.a(0), Rect(0, 0, 0, 0)); return 1; });
    U("CopyRect", 2, [](Call& c) -> uint32_t { writeRect(c.a(0), readRect(c.a(1))); return 1; });
    U("IsRectEmpty", 1, [](Call& c) -> uint32_t { return readRect(c.a(0)).empty(); });
    U("InflateRect", 3, [](Call& c) -> uint32_t {
        Rect r = readRect(c.a(0));
        writeRect(c.a(0), Rect(r.l - c.i(1), r.t - c.i(2), r.r + c.i(1), r.b + c.i(2)));
        return 1;
    });
    U("OffsetRect", 3, [](Call& c) -> uint32_t { writeRect(c.a(0), readRect(c.a(0)).offset(c.i(1), c.i(2))); return 1; });
    U("PtInRect", 3, [](Call& c) -> uint32_t { return readRect(c.a(0)).contains(c.i(1), c.i(2)); });
    U("IntersectRect", 3, [](Call& c) -> uint32_t {
        Rect r = readRect(c.a(1)).inter(readRect(c.a(2)));
        writeRect(c.a(0), r);
        return !r.empty();
    });
    U("UnionRect", 3, [](Call& c) -> uint32_t {
        Rect r = readRect(c.a(1)).unite(readRect(c.a(2)));
        writeRect(c.a(0), r);
        return !r.empty();
    });
    U("EqualRect", 2, [](Call& c) -> uint32_t {
        Rect a = readRect(c.a(0)), b = readRect(c.a(1));
        return a.l == b.l && a.t == b.t && a.r == b.r && a.b == b.b;
    });

    // ---- strings
    U("wsprintfA", -1, [](Call& c) -> uint32_t {
        std::string s = guestFormat(g.str(c.a(1)), emu::cpu->r[cpu::ESP] + 12);
        return (uint32_t)g.wstr(c.a(0), s, 1025);
    });
    U("wvsprintfA", 3, [](Call& c) -> uint32_t {
        std::string s = guestFormat(g.str(c.a(1)), c.a(2));
        return (uint32_t)g.wstr(c.a(0), s, 1025);
    });
    U("CharUpperA", 1, [](Call& c) -> uint32_t {
        uint32_t p = c.a(0);
        if (p < 0x10000) return (uint32_t)toupper((int)p);
        for (uint32_t a = p; g.rb(a); a++) g.wb(a, (uint8_t)toupper(g.rb(a)));
        return p;
    });
    U("CharLowerA", 1, [](Call& c) -> uint32_t {
        uint32_t p = c.a(0);
        if (p < 0x10000) return (uint32_t)tolower((int)p);
        for (uint32_t a = p; g.rb(a); a++) g.wb(a, (uint8_t)tolower(g.rb(a)));
        return p;
    });
    U("CharNextA", 1, [](Call& c) -> uint32_t { return g.rb(c.a(0)) ? c.a(0) + 1 : c.a(0); });
    U("CharPrevA", 2, [](Call& c) -> uint32_t { return c.a(1) > c.a(0) ? c.a(1) - 1 : c.a(0); });
    U("IsCharAlphaA", 1, [](Call& c) -> uint32_t { return isalpha((int)(c.a(0) & 0xff)) != 0; });
    U("IsCharAlphaNumericA", 1, [](Call& c) -> uint32_t { return isalnum((int)(c.a(0) & 0xff)) != 0; });

    // ---- help
    U("WinHelpA", 4, [](Call& c) -> uint32_t {
        winHelp(g.str(c.a(1)), c.a(2), c.a(3));
        return 1;
    });

    registerMenuApi();
    registerDialogApi();
}

// Creates the desktop window and system classes.
void userInit() {
    g_sys.startMs = host::ticks();
    auto desk = std::make_unique<WndClass>();
    desk->name = "#32769";
    desk->builtin = true;
    WndClass* dc = desk.get();
    g_sys.classes["#32769"] = std::move(desk);
    auto w = std::make_unique<Wnd>();
    w->h = 0x0010;
    w->cls = dc;
    w->style = WS_VISIBLE;
    w->wr = w->cr = Rect(0, 0, Sys::W, Sys::H);
    g_sys.desktop = w->h;
    g_sys.wnds[w->h] = std::move(w);
    registerBuiltinClasses();
    fillRectScreen(Rect(0, 0, Sys::W, Sys::H), C_BLACK);
}

}  // namespace ui

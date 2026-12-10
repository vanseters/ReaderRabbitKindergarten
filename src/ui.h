// Windows 95-style USER and GDI for 32-bit programs: windows, messages, menus, dialogs, controls and a
// 640x480 true-colour screen (reported to the game as 16-bit high colour). Converted from the Windows 3.1 runtime of The Yukon Trail port.
//
// Window, menu and GDI handles are small numbers (they fit in 16 bits) and are passed to the guest
// zero-extended.
#pragma once
#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "emu.h"
#include "vfs.h"

namespace ui {

using dos::upper;

// ---------------------------------------------------------------------------
// guest memory helpers (flat 32-bit addresses)
struct Guest {
    uint8_t rb(uint32_t a) const { return emu::mem->rb(a); }
    uint16_t rw(uint32_t a) const { return emu::mem->rw(a); }
    uint32_t rd(uint32_t a) const { return emu::mem->rd(a); }
    void wb(uint32_t a, uint8_t v) { emu::mem->wb(a, v); }
    void ww(uint32_t a, uint16_t v) { emu::mem->ww(a, v); }
    void wd(uint32_t a, uint32_t v) { emu::mem->wd(a, v); }
    std::string str(uint32_t a, size_t max = 4096) const { return a ? emu::mem->str(a, max) : std::string(); }
    std::string strn(uint32_t a, int n) const;  // n < 0: zero-terminated
    // writes with terminator, truncating to bufsize-1 characters; returns characters written
    size_t wstr(uint32_t a, const std::string& s, size_t bufsize);
    void rdbuf(uint32_t a, void* dst, size_t n) const { emu::mem->read(a, dst, (uint32_t)n); }
    void wrbuf(uint32_t a, const void* src, size_t n) { emu::mem->write(a, src, (uint32_t)n); }
    // calls a guest function (stdcall)
    uint32_t call(uint32_t fn, std::initializer_list<uint32_t> args);
    // temporary guest memory for passing structures to callbacks
    uint32_t scratchAlloc(uint32_t n);
    size_t scratchMark() const { return scratch.size(); }
    void scratchRelease(size_t mark);
    std::vector<uint32_t> scratch;
};
extern Guest g;

// ---------------------------------------------------------------------------
// geometry
struct Rect {
    int l = 0, t = 0, r = 0, b = 0;
    Rect() = default;
    Rect(int l_, int t_, int r_, int b_) : l(l_), t(t_), r(r_), b(b_) {}
    int w() const { return r - l; }
    int h() const { return b - t; }
    bool empty() const { return r <= l || b <= t; }
    bool contains(int x, int y) const { return x >= l && x < r && y >= t && y < b; }
    Rect offset(int dx, int dy) const { return Rect(l + dx, t + dy, r + dx, b + dy); }
    Rect inter(const Rect& o) const {
        Rect x(std::max(l, o.l), std::max(t, o.t), std::min(r, o.r), std::min(b, o.b));
        if (x.empty()) return Rect();
        return x;
    }
    Rect unite(const Rect& o) const {
        if (empty()) return o;
        if (o.empty()) return *this;
        return Rect(std::min(l, o.l), std::min(t, o.t), std::max(r, o.r), std::max(b, o.b));
    }
    Rect inflate(int d) const { return Rect(l - d, t - d, r + d, b + d); }
};
Rect readRect(uint32_t p);
void writeRect(uint32_t p, const Rect& r);

// Region as a list of disjoint rectangles.
struct Region {
    std::vector<Rect> rects;
    Region() = default;
    explicit Region(const Rect& r) { if (!r.empty()) rects.push_back(r); }
    bool empty() const { return rects.empty(); }
    Rect bounds() const;
    Region intersect(const Rect& r) const;
    Region intersect(const Region& o) const;
    Region subtract(const Rect& r) const;
    Region subtract(const Region& o) const;
    Region unite(const Region& o) const;
    Region offset(int dx, int dy) const;
    bool contains(int x, int y) const;
    void addRect(const Rect& r) { *this = unite(Region(r)); }
    static Region ellipse(const Rect& r);
    static Region roundRect(const Rect& r, int ew, int eh);
    static Region polygon(const std::vector<std::pair<int, int>>& pts, bool winding);
};

// ---------------------------------------------------------------------------
// GDI
enum class GdiType { Pen, Brush, Font, Bitmap, Palette, Region };

struct FontInst;

struct GdiObj {
    GdiType type;
    bool stock = false;
    // pen
    int penStyle = 0, penWidth = 1;
    uint32_t color = 0;
    // brush
    int brushStyle = 0;  // 0 solid, 1 hollow, 2 hatched, 3 pattern
    int hatch = 0;
    uint16_t patternBitmap = 0;
    // font
    std::vector<uint8_t> logfont;  // LOGFONT in the Windows 3.1 layout (50 bytes); see lf32to16
    std::shared_ptr<FontInst> font;
    // bitmap: 8-bit indices (mono: 0/1) either in `bits` or, for DIB sections / WinG bitmaps, in guest
    // memory at guestBits with the given pitch (negative for bottom-up)
    int bw = 0, bh = 0, bpp = 8;  // 1, 8, 16, 24 or 32
    bool rgb565 = false;          // 16 bpp: 565 rather than 555
    std::vector<uint8_t> bits;
    uint32_t guestBits = 0;
    int guestPitch = 0;
    std::vector<std::array<uint8_t, 3>> colorTable;  // DIB section colours (r,g,b); empty = system palette
    uint16_t selectedIn = 0;
    // palette
    std::vector<std::array<uint8_t, 4>> pal;  // r,g,b,flags
    std::vector<uint8_t> palMap;             // logical index -> system index
    // region
    Region rgn;
};

struct DC {
    uint16_t h = 0;
    uint16_t hwnd = 0;     // window DC
    bool memory = false;   // memory DC
    bool paint = false;    // created by BeginPaint
    bool clientArea = true;
    uint16_t pen = 0, brush = 0, font = 0, bitmap = 0, palette = 0;
    uint32_t textColor = 0, bkColor = 0xffffff;
    int bkMode = 2;  // OPAQUE
    int rop2 = 13;   // R2_COPYPEN
    uint16_t textAlign = 0;
    int curX = 0, curY = 0;
    bool hasClip = false;
    Region clip;          // app clip region (DC coords)
    Region paintRgn;      // update region during paint (screen coords)
    bool hasPaintRgn = false;
};

// ---------------------------------------------------------------------------
// fonts
struct Glyph {
    int w = 0, h = 0, left = 0, top = 0, adv = 0;
    std::vector<uint8_t> px;  // w*h, 0/1
};

struct FontInst {
    int height = 0, ascent = 0, descent = 0, intLeading = 0, extLeading = 0;
    int avgWidth = 0, maxWidth = 0;
    int weight = 400;
    bool italic = false, underline = false, strike = false;
    int pitchFamily = 0;
    std::string face;
    void* ftFace = nullptr;
    int pixelSize = 0;
    bool synthBold = false;
    std::map<int, Glyph> cache;
    const Glyph& glyph(uint8_t ch);
    int textWidth(const std::string& s);
};
std::shared_ptr<FontInst> fontCreate(const uint8_t* logfont16);
bool fontInit();
bool fontAddFile(const std::string& hostPath);  // a TrueType font from the game's disc
std::vector<std::string> fontFamilies();
// Win32 LOGFONTA (60 bytes) -> Windows 3.1 LOGFONT (50 bytes)
std::vector<uint8_t> lf32to16(const uint8_t* lf32);
void lf16to32(const uint8_t* lf16, uint8_t* lf32);

// ---------------------------------------------------------------------------
// USER
struct Menu;
struct Wnd;

using NativeWndProc = std::function<uint32_t(Wnd*, uint32_t msg, uint32_t wp, uint32_t lp)>;
// Creates a guest-callable window procedure implemented natively.
uint32_t makeNativeWndProc(NativeWndProc fn);
NativeWndProc* nativeWndProc(uint32_t addr);  // nullptr if addr is a guest procedure

struct WndClass {
    std::string name;
    uint32_t style = 0;
    uint32_t wndProc = 0;  // guest address or native thunk
    int clsExtra = 0, wndExtra = 0;
    uint32_t hInstance = 0;
    uint16_t hIcon = 0, hCursor = 0, hbrBackground = 0;
    std::string menuName;
    std::vector<uint8_t> extra;
    bool builtin = false;
};

struct Control;  // native control state
struct ControlDeleter { void operator()(Control* c) const; };

struct ScrollInfo {
    int min = 0, max = 100, pos = 0;
    bool visible = false;
};

struct Wnd {
    uint16_t h = 0;
    WndClass* cls = nullptr;
    uint32_t style = 0, exStyle = 0;
    Rect wr;  // window rect, screen coords
    Rect cr;  // client rect, screen coords
    uint16_t parent = 0, owner = 0;
    uint32_t id = 0;       // control id
    uint16_t hmenu = 0;    // menu bar
    uint32_t hInstance = 0;
    std::vector<uint16_t> children;  // z-order, topmost first
    std::vector<uint8_t> extra;
    std::string text;
    uint32_t wndProc = 0;
    uint32_t userData = 0;  // GWL_USERDATA
    Region invalid;  // client coords
    bool erase = false;
    bool ncDirty = true;
    bool destroyed = false;
    uint16_t font = 0;  // WM_SETFONT
    ScrollInfo vscroll, hscroll;
    std::unique_ptr<Control, ControlDeleter> ctl;
    // dialog
    bool isDialog = false;
    uint32_t dlgProc = 0;
    bool dlgEnded = false;
    int dlgResult = 0;
    uint32_t dlgMsgResult = 0;  // DWL_MSGRESULT
    uint32_t dlgUser = 0;       // DWL_USER
    uint16_t dlgFocusSave = 0;
    uint16_t defId = 1;
    std::map<std::string, uint32_t> props;
};

struct MenuItem {
    uint32_t flags = 0;
    uint32_t id = 0;
    std::string text;
    uint16_t popup = 0;  // submenu handle
    Rect rc;             // layout (menu-relative)
};

struct Menu {
    uint16_t h = 0;
    bool isPopup = false;
    std::vector<MenuItem> items;
};

struct Msg {
    uint16_t hwnd = 0;
    uint32_t message = 0, wParam = 0, lParam = 0;
    uint32_t time = 0;
    int x = 0, y = 0;
};

struct Timer {
    uint16_t hwnd;
    uint32_t id;
    uint32_t interval;
    uint32_t proc;
    uint64_t next;
};

// System-wide state.
struct Sys {
    // screen
    static constexpr int W = 640, H = 480;
    std::vector<uint32_t> screen = std::vector<uint32_t>(W * H, 0);  // 0x00RRGGBB
    std::array<std::array<uint8_t, 3>, 256> syspal{};
    bool palChanged = true;
    bool noStatic = false;  // SetSystemPaletteUse(SYSPAL_NOSTATIC)
    uint16_t realizedPalette = 0;

    // GDI
    std::map<uint16_t, std::unique_ptr<GdiObj>> objs;
    std::map<uint16_t, std::unique_ptr<DC>> dcs;
    uint16_t nextGdi = 0x2000;
    uint16_t stock[20] = {};

    // USER
    std::map<std::string, std::unique_ptr<WndClass>> classes;
    std::map<uint16_t, std::unique_ptr<Wnd>> wnds;
    std::map<uint16_t, std::unique_ptr<Menu>> menus;
    uint16_t nextWnd = 0x1000;
    uint16_t nextMenu = 0x0800;
    uint16_t desktop = 0;
    uint16_t focus = 0, active = 0, capture = 0;
    std::deque<Msg> queue;
    std::vector<Timer> timers;
    bool quitPosted = false;
    int quitCode = 0;
    int mouseX = 320, mouseY = 240;
    uint16_t mouseButtons = 0;
    bool keyState[256] = {};
    bool keyToggle[256] = {};
    uint16_t cursor = 0;  // current cursor handle
    int cursorShow = 0;
    // caret
    uint16_t caretWnd = 0;
    int caretX = 0, caretY = 0, caretW = 0, caretH = 0, caretHide = 1;
    // pending chars from keyboard
    std::deque<std::pair<uint16_t, uint8_t>> pendingChars;
    uint64_t startMs = 0;
    bool quit = false;  // host asked to quit and there is no window to close
};

extern Sys g_sys;

// helpers implemented across modules
uint32_t nowMs();
uint16_t gdiAdd(std::unique_ptr<GdiObj> o);
GdiObj* gdiGet(uint16_t h, GdiType t);
GdiObj* gdiGetAny(uint16_t h);
DC* dcGet(uint16_t h);
uint16_t dcCreateForWindow(uint16_t hwnd, bool client, bool paint);
uint16_t dcCreateMemory();
uint16_t dcForSurface(uint32_t bits, int w, int h, int pitch, int bpp, uint16_t& bitmap);
void dcRelease(uint16_t hdc);
uint8_t colorToIndex(DC* dc, uint32_t colorref);
uint8_t nearestSysColor(int r, int g, int b);
uint32_t indexToScreenPixel(uint8_t i);  // system palette index -> screen pixel
void fillRectDC(DC* dc, const Rect& r, uint32_t brush);
void fillRectScreen(const Rect& r, uint8_t color);
void frameRectScreen(const Rect& r, uint8_t color);
void drawTextScreen(int x, int y, const std::string& s, uint8_t color, FontInst* f, const Rect& clip);
int drawTextDC(DC* dc, const std::string& text, Rect rc, uint32_t format);
void textOutDC(DC* dc, int x, int y, const std::string& s, const Rect* opaque = nullptr);
FontInst* dcFont(DC* dc);
FontInst* sysFont();     // menus and captions
FontInst* dlgFont();     // MS Sans Serif 8
uint16_t stockObject(int i);
void gdiInitStock();
void setStaticColors();
Region visibleRegion(Wnd* w, bool client);
void invertRectDC(DC* dc, const Rect& r);
void scrollDC(DC* dc, int dx, int dy, const Rect& scroll, const Rect& clip);
void blitBitmapToDC(DC* dst, int dx, int dy, int w, int h, GdiObj* bm, int sx, int sy, int sw, int sh);

Wnd* wndGet(uint16_t h);
Wnd* topLevel(Wnd* w);
uint32_t sendMessage(uint16_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp);
uint32_t callWndProc(uint32_t proc, uint16_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp);
void postMessage(uint16_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp);
uint32_t defWindowProc(Wnd* w, uint32_t msg, uint32_t wp, uint32_t lp);
void invalidate(Wnd* w, const Rect* rc, bool erase);
void invalidateTree(Wnd* w, const Rect& scr);
void invalidateScreenRect(const Rect& r);  // invalidates everything overlapping (screen coords)
uint16_t createWindow(uint32_t exStyle, const std::string& cls, const std::string& title, uint32_t style, int x, int y,
                      int cx, int cy, uint16_t parent, uint32_t menuOrId, uint32_t hInst, uint32_t param);
void destroyWindow(uint16_t h);
bool isVisible(Wnd* w);
bool isEnabledDeep(Wnd* w);
void setFocus(uint16_t h);
void setActive(uint16_t h);
void showWindow(Wnd* w, int cmd);
void moveWindow(Wnd* w, int x, int y, int cx, int cy, bool repaint);
void recalcClient(Wnd* w);
void bringToTop(Wnd* w);
uint16_t windowFromPoint(int x, int y, int* hit);
void registerBuiltinClasses();
void paintNC(Wnd* w);
void redrawAll();
void updateWindow(uint16_t h);
Rect menuBarRect(Wnd* w);
Wnd* mainAppWindow();

// dialogs / message boxes
int dialogBox(uint32_t hInst, const std::vector<uint8_t>& tmpl, uint16_t owner, uint32_t dlgProc, uint32_t param);
uint16_t createDialog(uint32_t hInst, const std::vector<uint8_t>& t, uint16_t owner, uint32_t dlgProc, uint32_t param);
int messageBox(uint16_t owner, const std::string& text, const std::string& caption, uint32_t type);
void endDialog(Wnd* w, int result);
bool isDialogMessage(Wnd* dlg, Msg& m);
Wnd* dlgItem(Wnd* dlg, uint32_t id);

// message pump
bool getMessage(Msg& m, bool remove, bool wait, uint16_t hwndFilter = 0, uint32_t minMsg = 0, uint32_t maxMsg = 0);
uint32_t dispatchMessage(const Msg& m);
void translateMessage(const Msg& m);
void pumpHost(int waitMs);
void defaultPaint(Wnd* w);  // DefWindowProc's WM_PAINT
void collectHostEvents();  // safe between guest instructions: queues host input for the next pumpHost
void present(bool force = false);
void composeFrame(std::vector<uint32_t>& argb);
void overlayCursor(std::vector<uint32_t>& argb, int w, int h);

// menus
uint16_t menuLoad(const std::vector<uint8_t>& res);
uint16_t menuCreate(bool popup);
Menu* menuGet(uint16_t h);
MenuItem* menuFindItem(uint16_t hmenu, uint32_t idOrPos, bool byPosition, Menu** owner = nullptr);
int menuBarHeight(Wnd* w);
void menuDrawBar(Wnd* w);
bool menuMouse(int type, int x, int y);  // returns true if consumed
bool menuKey(uint32_t vk, bool alt);
bool menuActive();
uint32_t trackPopupMenu(uint16_t hmenu, uint32_t flags, int x, int y, uint16_t owner);

// cursors
uint16_t loadCursorResource(uint32_t hInst, uint32_t name);
uint16_t createCursor(int hx, int hy, int w, int h, uint32_t andBits, uint32_t xorBits);

// resources (module-aware)
std::vector<uint8_t> loadResource(uint32_t hInst, uint32_t type, uint32_t name);
std::string resName(uint32_t name);  // for logging

// modules
void registerUser32();
void registerGdi32();
void registerDialogApi();
void registerComdlg32();
void registerWinHelp();
void userInit();
void winHelp(const std::string& file, uint32_t cmd, uint32_t data);

// standard colors (system palette indices for the 20 static colors)
enum : uint8_t {
    C_BLACK = 0, C_DKRED = 1, C_DKGREEN = 2, C_DKYELLOW = 3, C_DKBLUE = 4, C_DKMAGENTA = 5, C_DKCYAN = 6,
    C_LTGRAY = 7, C_MONEYGREEN = 8, C_SKYBLUE = 9, C_CREAM = 246, C_MEDGRAY = 247, C_DKGRAY = 248, C_RED = 249,
    C_GREEN = 250, C_YELLOW = 251, C_BLUE = 252, C_MAGENTA = 253, C_CYAN = 254, C_WHITE = 255
};

// message constants (Win32 values)
enum : uint32_t {
    WM_NULL = 0, WM_CREATE = 1, WM_DESTROY = 2, WM_MOVE = 3, WM_SIZE = 5, WM_ACTIVATE = 6, WM_SETFOCUS = 7,
    WM_KILLFOCUS = 8, WM_ENABLE = 0x0a, WM_SETREDRAW = 0x0b, WM_SETTEXT = 0x0c, WM_GETTEXT = 0x0d,
    WM_GETTEXTLENGTH = 0x0e, WM_PAINT = 0x0f, WM_CLOSE = 0x10, WM_QUERYENDSESSION = 0x11, WM_QUIT = 0x12,
    WM_ERASEBKGND = 0x14, WM_SYSCOLORCHANGE = 0x15, WM_SHOWWINDOW = 0x18, WM_ACTIVATEAPP = 0x1c,
    WM_CANCELMODE = 0x1f, WM_SETCURSOR = 0x20, WM_MOUSEACTIVATE = 0x21, WM_GETMINMAXINFO = 0x24,
    WM_DRAWITEM = 0x2b, WM_MEASUREITEM = 0x2c, WM_SETFONT = 0x30, WM_GETFONT = 0x31,
    WM_WINDOWPOSCHANGING = 0x46, WM_WINDOWPOSCHANGED = 0x47, WM_NCCREATE = 0x81,
    WM_NCDESTROY = 0x82, WM_NCCALCSIZE = 0x83, WM_NCHITTEST = 0x84, WM_NCPAINT = 0x85, WM_NCACTIVATE = 0x86,
    WM_GETDLGCODE = 0x87, WM_NCMOUSEMOVE = 0xa0, WM_NCLBUTTONDOWN = 0xa1, WM_NCLBUTTONUP = 0xa2,
    WM_NCLBUTTONDBLCLK = 0xa3, WM_KEYDOWN = 0x100, WM_KEYUP = 0x101, WM_CHAR = 0x102, WM_SYSKEYDOWN = 0x104,
    WM_SYSKEYUP = 0x105, WM_SYSCHAR = 0x106, WM_INITDIALOG = 0x110, WM_COMMAND = 0x111, WM_SYSCOMMAND = 0x112,
    WM_TIMER = 0x113, WM_HSCROLL = 0x114, WM_VSCROLL = 0x115, WM_INITMENU = 0x116, WM_INITMENUPOPUP = 0x117,
    WM_MENUSELECT = 0x11f, WM_ENTERIDLE = 0x121, WM_CTLCOLORMSGBOX = 0x132, WM_CTLCOLOREDIT = 0x133,
    WM_CTLCOLORLISTBOX = 0x134, WM_CTLCOLORBTN = 0x135, WM_CTLCOLORDLG = 0x136, WM_CTLCOLORSCROLLBAR = 0x137,
    WM_CTLCOLORSTATIC = 0x138, WM_MOUSEMOVE = 0x200, WM_LBUTTONDOWN = 0x201,
    WM_LBUTTONUP = 0x202, WM_LBUTTONDBLCLK = 0x203, WM_RBUTTONDOWN = 0x204, WM_RBUTTONUP = 0x205,
    WM_RBUTTONDBLCLK = 0x206, WM_PARENTNOTIFY = 0x210, WM_ENTERMENULOOP = 0x211, WM_EXITMENULOOP = 0x212,
    WM_CAPTURECHANGED = 0x215, WM_QUERYNEWPALETTE = 0x30f, WM_PALETTEISCHANGING = 0x310,
    WM_PALETTECHANGED = 0x311, WM_USER = 0x400, MM_WOM_OPEN = 0x3bb, MM_WOM_CLOSE = 0x3bc, MM_WOM_DONE = 0x3bd,
    MM_MCINOTIFY = 0x3b9,
    // internal: SetScrollPos/Range on a scroll bar control
    UIM_SETSCROLL = 0x7fe0, UIM_GETSCROLL = 0x7fe1, UIM_ALLOC = 0x7fff0000u
};

enum : uint32_t {
    WS_OVERLAPPED = 0, WS_POPUP = 0x80000000u, WS_CHILD = 0x40000000u, WS_MINIMIZE = 0x20000000u,
    WS_VISIBLE = 0x10000000u, WS_DISABLED = 0x08000000u, WS_CLIPSIBLINGS = 0x04000000u,
    WS_CLIPCHILDREN = 0x02000000u, WS_MAXIMIZE = 0x01000000u, WS_CAPTION = 0x00c00000u, WS_BORDER = 0x00800000u,
    WS_DLGFRAME = 0x00400000u, WS_VSCROLL = 0x00200000u, WS_HSCROLL = 0x00100000u, WS_SYSMENU = 0x00080000u,
    WS_THICKFRAME = 0x00040000u, WS_GROUP = 0x00020000u, WS_TABSTOP = 0x00010000u, WS_MINIMIZEBOX = 0x00020000u,
    WS_MAXIMIZEBOX = 0x00010000u,
    WS_EX_DLGMODALFRAME = 1, WS_EX_TOPMOST = 8, WS_EX_TOOLWINDOW = 0x80, WS_EX_WINDOWEDGE = 0x100,
    WS_EX_CLIENTEDGE = 0x200, WS_EX_STATICEDGE = 0x20000
};

inline uint32_t MAKELONG(uint32_t lo, uint32_t hi) { return (lo & 0xffff) | (hi << 16); }

}  // namespace ui

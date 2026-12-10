// The rest of KERNEL32, USER32, GDI32 and WINMM that MFC42.DLL and rrk32.exe import. MFC imports far more
// than the game uses (MDI, print preview, metafiles, OLE helpers); those get simple, harmless versions.
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <map>

#include "emu.h"
#include "host.h"
#include "vfs.h"

namespace ui {
extern uint32_t g_cbtHook;
}

namespace emu {

// ---------------------------------------------------------------- multimedia timers (timeSetEvent)
// On Windows the callbacks run on a timer thread. Here they run at the next API call that waits or polls
// (PeekMessage, GetMessage, Sleep, timeGetTime), which is when the game's own thread would let them in.
struct MmTimer {
    uint32_t id, delay, proc, user, flags;
    uint64_t next;
};
static std::map<uint32_t, MmTimer> g_mmTimers;
static uint32_t g_nextMmTimer = 1;

void runTimerEvents() {
    static bool busy = false;
    if (busy || g_mmTimers.empty()) return;
    busy = true;
    uint64_t now = nowMs();
    std::vector<uint32_t> ids;
    for (auto& kv : g_mmTimers) if (kv.second.next <= now) ids.push_back(kv.first);
    for (uint32_t id : ids) {
        auto it = g_mmTimers.find(id);
        if (it == g_mmTimers.end()) continue;
        MmTimer t = it->second;
        if (t.flags & 1) it->second.next = std::max(now, t.next + std::max<uint32_t>(t.delay, 1));  // TIME_PERIODIC
        else g_mmTimers.erase(it);
        if (!(t.flags & 0x10) && t.proc && cpu->fault.empty() && !cpu->halted)  // not TIME_CALLBACK_EVENT_*
            cpu->call(t.proc, {t.id, 0, t.user, 0, 0});
    }
    busy = false;
}

static uint32_t k32(const char* name, std::initializer_list<uint32_t> args) {
    uint32_t fn = apiAddress("kernel32.dll", name);
    return fn ? cpu->call(fn, args) : 0;
}

void registerWin32Ext() {
    const std::string K = "KERNEL32.dll", U = "USER32.dll", G = "GDI32.dll", W = "WINMM.dll";

    // ---------------------------------------------------------------- KERNEL32
    defineApi(K, "GetProcessVersion", 1, [](Call&) -> uint32_t { return 0x00040000; });  // Windows 4.0
    defineApi(K, "GetThreadLocale", 0, [](Call&) -> uint32_t { return 0x0409; });
    defineApi(K, "GetUserDefaultLCID", 0, [](Call&) -> uint32_t { return 0x0409; });
    defineApi(K, "IsDBCSLeadByte", 1, [](Call&) -> uint32_t { return 0; });
    defineApi(K, "GetStringTypeExA", 5, [](Call& c) -> uint32_t {
        // CT_CTYPE1 classification
        std::string s = c.s(2);
        int n = (int32_t)c.a(3) < 0 ? (int)s.size() + 1 : (int)c.a(3);
        for (int i = 0; i < n; i++) {
            uint8_t ch = (uint8_t)mem->rb(c.a(2) + i);
            uint16_t t = 0;
            if (isupper(ch)) t |= 0x001;
            if (islower(ch)) t |= 0x002;
            if (isdigit(ch)) t |= 0x004;
            if (isspace(ch)) t |= 0x008;
            if (ispunct(ch)) t |= 0x010;
            if (iscntrl(ch)) t |= 0x020;
            if (ch == ' ' || ch == '\t') t |= 0x040;
            if (isxdigit(ch)) t |= 0x080;
            if (isalpha(ch)) t |= 0x100;
            mem->ww(c.a(4) + 2 * i, t);
        }
        return 1;
    });
    defineApi(K, "LockFile", 5, [](Call&) -> uint32_t { return 1; });
    defineApi(K, "UnlockFile", 5, [](Call&) -> uint32_t { return 1; });
    defineApi(K, "FormatMessageA", 7, [](Call& c) -> uint32_t {
        char b[64];
        snprintf(b, sizeof b, "Error %u.", c.a(2));
        std::string s = b;
        if (c.a(0) & 0x100) {  // FORMAT_MESSAGE_ALLOCATE_BUFFER
            mem->wd(c.a(4), allocString(s));
        } else if (c.a(4) && c.a(5)) {
            mem->wstr(c.a(4), s.substr(0, c.a(5) - 1));
        }
        return (uint32_t)s.size();
    });
    defineApi(K, "CreateSemaphoreA", 4, [](Call&) -> uint32_t { return addHandle(std::make_shared<Object>(), HType::Event); });
    defineApi(K, "ReleaseSemaphore", 3, [](Call& c) -> uint32_t { if (c.a(2)) mem->wd(c.a(2), 0); return 1; });
    defineApi(K, "WaitForMultipleObjects", 4, [](Call&) -> uint32_t { return 0; });
    defineApi(K, "ResumeThread", 1, [](Call&) -> uint32_t { return 1; });
    defineApi(K, "SuspendThread", 1, [](Call&) -> uint32_t { return 0; });
    defineApi(K, "SetThreadPriority", 2, [](Call&) -> uint32_t { return 1; });
    defineApi(K, "DuplicateHandle", 7, [](Call& c) -> uint32_t {
        if (c.a(3)) mem->wd(c.a(3), c.a(1));
        return 1;
    });
    defineApi(K, "VirtualProtect", 4, [](Call& c) -> uint32_t { if (c.a(3)) mem->wd(c.a(3), 0x04); return 1; });
    defineApi(K, "lstrlenW", 1, [](Call& c) -> uint32_t {
        uint32_t n = 0;
        if (c.a(0)) while (mem->rw(c.a(0) + 2 * n)) n++;
        return n;
    });
    defineApi(K, "lstrcpyW", 2, [](Call& c) -> uint32_t {
        for (uint32_t i = 0;; i++) { uint16_t w = mem->rw(c.a(1) + 2 * i); mem->ww(c.a(0) + 2 * i, w); if (!w) break; }
        return c.a(0);
    });
    defineApi(K, "IsBadStringPtrW", 2, [](Call& c) -> uint32_t { return mem->valid(c.a(0), 2) ? 0 : 1; });
    defineApi(K, "GetTempFileNameA", 4, [](Call& c) -> uint32_t {
        static uint32_t n = 1;
        uint32_t u = c.a(2) ? c.a(2) : n++;
        char b[32];
        snprintf(b, sizeof b, "%.3s%04X.TMP", c.s(1).c_str(), u & 0xffff);
        std::string p = c.s(0);
        if (!p.empty() && p.back() != '\\') p += '\\';
        mem->wstr(c.a(3), p + b);
        return u;
    });
    defineApi(K, "SearchPathA", 6, [](Call& c) -> uint32_t {
        std::string name = c.s(1) + (c.a(2) && c.s(1).find('.') == std::string::npos ? c.s(2) : "");
        std::vector<std::string> dirs;
        if (c.a(0)) dirs.push_back(c.s(0));
        else dirs = {dos::g_vfs.cwd(), "C:\\WINDOWS\\SYSTEM", "C:\\WINDOWS"};
        for (auto& d : dirs) {
            std::string p = d + (d.empty() || d.back() == '\\' ? "" : "\\") + name;
            if (dos::g_vfs.exists(p) && !dos::g_vfs.isDir(p)) {
                std::string a = dos::g_vfs.absolute(p);
                if (a.size() + 1 > c.a(3)) return (uint32_t)a.size() + 1;
                mem->wstr(c.a(4), a);
                if (c.a(5)) mem->wd(c.a(5), c.a(4) + (uint32_t)a.find_last_of('\\') + 1);
                return (uint32_t)a.size();
            }
        }
        setLastError(2);
        return 0;
    });
    // global atoms
    {
        static std::map<uint32_t, std::string> atoms;
        defineApi(K, "GlobalAddAtomA", 1, [](Call& c) -> uint32_t {
            if (c.a(0) < 0x10000) return c.a(0);
            std::string s = dos::upper(c.s(0));
            for (auto& kv : atoms) if (dos::upper(kv.second) == s) return kv.first;
            uint32_t a = 0xc000 + (uint32_t)atoms.size();
            atoms[a] = c.s(0);
            return a;
        });
        defineApi(K, "GlobalDeleteAtom", 1, [](Call&) -> uint32_t { return 0; });
        defineApi(K, "GlobalGetAtomNameA", 3, [](Call& c) -> uint32_t {
            auto it = atoms.find(c.a(0) & 0xffff);
            if (it == atoms.end() || !c.a(2)) return 0;
            std::string s = it->second.substr(0, c.a(2) - 1);
            mem->wstr(c.a(1), s);
            return (uint32_t)s.size();
        });
    }

    // ---------------------------------------------------------------- USER32
    defineApi(U, "SetWindowsHookExA", 4, [](Call& c) -> uint32_t {
        if ((int32_t)c.a(0) == 5) ui::g_cbtHook = c.a(1);  // WH_CBT
        return 0x5000 + (c.a(0) & 0xff);
    });
    defineApi(U, "UnhookWindowsHookEx", 1, [](Call& c) -> uint32_t {
        if (c.a(0) == 0x5005) ui::g_cbtHook = 0;
        return 1;
    });
    defineApi(U, "CallNextHookEx", 4, [](Call&) -> uint32_t { return 0; });
    defineApi(U, "MsgWaitForMultipleObjects", 5, [](Call& c) -> uint32_t { return c.a(0); });  // WAIT_OBJECT_0 + n: input
    defineApi(U, "GetLastActivePopup", 1, [](Call& c) -> uint32_t { return c.a(0); });
    defineApi(U, "GetWindowThreadProcessId", 2, [](Call& c) -> uint32_t { if (c.a(1)) mem->wd(c.a(1), 1); return 2; });
    defineApi(U, "PostThreadMessageA", 4, [](Call& c) -> uint32_t {
        uint32_t fn = apiAddress("user32.dll", "PostMessageA");
        return fn ? cpu->call(fn, {0, c.a(1), c.a(2), c.a(3)}) : 0;
    });
    defineApi(U, "CharToOemA", 2, [](Call& c) -> uint32_t { if (c.a(0) != c.a(1)) mem->wstr(c.a(1), c.s(0)); return 1; });
    defineApi(U, "OemToCharA", 2, [](Call& c) -> uint32_t { if (c.a(0) != c.a(1)) mem->wstr(c.a(1), c.s(0)); return 1; });
    defineApi(U, "GetWindowPlacement", 2, [](Call& c) -> uint32_t {
        uint32_t p = c.a(1);
        memset(mem->ptr(p), 0, 44);
        mem->wd(p, 44);
        mem->wd(p + 8, 1);  // SW_SHOWNORMAL
        uint32_t r = alloc(16);
        uint32_t fn = apiAddress("user32.dll", "GetWindowRect");
        if (fn) cpu->call(fn, {c.a(0), r});
        mem->write(p + 28, mem->ptr(r), 16);
        free(r);
        return 1;
    });
    defineApi(U, "SetWindowPlacement", 2, [](Call&) -> uint32_t { return 1; });
    defineApi(U, "SetScrollInfo", 4, [](Call&) -> uint32_t { return 0; });
    defineApi(U, "GetScrollInfo", 3, [](Call&) -> uint32_t { return 0; });
    defineApi(U, "BeginDeferWindowPos", 1, [](Call&) -> uint32_t { return 0x6000; });
    defineApi(U, "DeferWindowPos", 8, [](Call& c) -> uint32_t {
        uint32_t fn = apiAddress("user32.dll", "SetWindowPos");
        if (fn) cpu->call(fn, {c.a(1), c.a(2), c.a(3), c.a(4), c.a(5), c.a(6), c.a(7)});
        return c.a(0);
    });
    defineApi(U, "EndDeferWindowPos", 1, [](Call&) -> uint32_t { return 1; });
    defineApi(U, "ReuseDDElParam", 5, [](Call& c) -> uint32_t { return (c.a(4) << 16) | (c.a(3) & 0xffff); });
    defineApi(U, "UnpackDDElParam", 4, [](Call& c) -> uint32_t {
        if (c.a(2)) mem->wd(c.a(2), c.a(1) & 0xffff);
        if (c.a(3)) mem->wd(c.a(3), c.a(1) >> 16);
        return 1;
    });
    defineApi(U, "DefFrameProcA", 5, [](Call& c) -> uint32_t {
        uint32_t fn = apiAddress("user32.dll", "DefWindowProcA");
        return fn ? cpu->call(fn, {c.a(0), c.a(2), c.a(3), c.a(4)}) : 0;
    });
    defineApi(U, "DefMDIChildProcA", 4, [](Call& c) -> uint32_t {
        uint32_t fn = apiAddress("user32.dll", "DefWindowProcA");
        return fn ? cpu->call(fn, {c.a(0), c.a(1), c.a(2), c.a(3)}) : 0;
    });
    defineApi(U, "TranslateMDISysAccel", 2, [](Call&) -> uint32_t { return 0; });
    defineApi(U, "LoadBitmapA", 2, [](Call&) -> uint32_t { return 0; });
    defineApi(U, "GetTabbedTextExtentA", 5, [](Call& c) -> uint32_t {
        uint32_t fn = apiAddress("gdi32.dll", "GetTextExtentPointA"), sz = alloc(8);
        if (fn) cpu->call(fn, {c.a(0), c.a(1), c.a(2), sz});
        uint32_t r = (mem->rd(sz + 4) << 16) | (mem->rd(sz) & 0xffff);
        free(sz);
        return r;
    });
    defineApi(U, "TabbedTextOutA", 8, [](Call& c) -> uint32_t {
        uint32_t fn = apiAddress("gdi32.dll", "TextOutA");
        if (fn) cpu->call(fn, {c.a(0), c.a(1), c.a(2), c.a(3), c.a(4)});
        return 0;
    });
    defineApi(U, "GrayStringA", 9, [](Call&) -> uint32_t { return 1; });
    defineApi(U, "ScrollWindowEx", 8, [](Call&) -> uint32_t { return 1; });
    defineApi(U, "SetMenuItemBitmaps", 5, [](Call&) -> uint32_t { return 1; });
    defineApi(U, "GetMenuCheckMarkDimensions", 0, [](Call&) -> uint32_t { return (13u << 16) | 13; });
    defineApi(U, "IsClipboardFormatAvailable", 1, [](Call&) -> uint32_t { return 0; });
    defineApi(U, "CountClipboardFormats", 0, [](Call&) -> uint32_t { return 0; });
    defineApi(U, "RegisterClipboardFormatA", 1, [](Call&) -> uint32_t { static uint32_t n = 0xc100; return n++; });
    defineApi(U, "ShowOwnedPopups", 2, [](Call&) -> uint32_t { return 1; });
    defineApi(U, "CopyAcceleratorTableA", 3, [](Call&) -> uint32_t { return 0; });
    defineApi(U, "GetNextDlgGroupItem", 3, [](Call& c) -> uint32_t { return c.a(1); });
    defineApi(U, "DrawEdge", 4, [](Call&) -> uint32_t { return 1; });
    defineApi(U, "GetUpdateRgn", 3, [](Call&) -> uint32_t { return 1; });  // NULLREGION

    // ---------------------------------------------------------------- GDI32 (MFC's CDC wrappers)
    auto zeroPoint = [](uint32_t p) { if (p) { mem->wd(p, 0); mem->wd(p + 4, 0); } };
    defineApi(G, "SaveDC", 1, [](Call&) -> uint32_t { return 1; });
    defineApi(G, "RestoreDC", 2, [](Call&) -> uint32_t { return 1; });
    defineApi(G, "GetMapMode", 1, [](Call&) -> uint32_t { return 1; });  // MM_TEXT
    defineApi(G, "GetPolyFillMode", 1, [](Call&) -> uint32_t { return 1; });
    defineApi(G, "SetPolyFillMode", 2, [](Call&) -> uint32_t { return 1; });
    defineApi(G, "GetROP2", 1, [](Call&) -> uint32_t { return 13; });
    defineApi(G, "GetTextAlign", 1, [](Call&) -> uint32_t { return 0; });
    defineApi(G, "GetStretchBltMode", 1, [](Call&) -> uint32_t { return 3; });
    for (const char* n : {"SetViewportOrgEx", "SetWindowOrgEx", "OffsetViewportOrgEx", "OffsetWindowOrgEx", "SetViewportExtEx",
                          "SetWindowExtEx", "SetBrushOrgEx"}) {
        bool ext = strstr(n, "Ext") != nullptr;
        defineApi(G, n, 4, [zeroPoint, ext](Call& c) -> uint32_t {
            if (c.a(3)) { mem->wd(c.a(3), ext ? 1 : 0); mem->wd(c.a(3) + 4, ext ? 1 : 0); }
            (void)zeroPoint;
            return 1;
        });
    }
    defineApi(G, "ScaleViewportExtEx", 6, [](Call& c) -> uint32_t { if (c.a(5)) { mem->wd(c.a(5), 1); mem->wd(c.a(5) + 4, 1); } return 1; });
    defineApi(G, "ScaleWindowExtEx", 6, [](Call& c) -> uint32_t { if (c.a(5)) { mem->wd(c.a(5), 1); mem->wd(c.a(5) + 4, 1); } return 1; });
    defineApi(G, "GetViewportOrgEx", 2, [zeroPoint](Call& c) -> uint32_t { zeroPoint(c.a(1)); return 1; });
    defineApi(G, "GetWindowOrgEx", 2, [zeroPoint](Call& c) -> uint32_t { zeroPoint(c.a(1)); return 1; });
    defineApi(G, "GetViewportExtEx", 2, [](Call& c) -> uint32_t { mem->wd(c.a(1), 1); mem->wd(c.a(1) + 4, 1); return 1; });
    defineApi(G, "GetWindowExtEx", 2, [](Call& c) -> uint32_t { mem->wd(c.a(1), 1); mem->wd(c.a(1) + 4, 1); return 1; });
    defineApi(G, "GetCurrentPositionEx", 2, [zeroPoint](Call& c) -> uint32_t { zeroPoint(c.a(1)); return 1; });
    defineApi(G, "LPtoDP", 3, [](Call&) -> uint32_t { return 1; });
    defineApi(G, "DPtoLP", 3, [](Call&) -> uint32_t { return 1; });
    defineApi(G, "SetMapperFlags", 2, [](Call&) -> uint32_t { return 0; });
    defineApi(G, "SetTextCharacterExtra", 2, [](Call&) -> uint32_t { return 0; });
    defineApi(G, "SetTextJustification", 3, [](Call&) -> uint32_t { return 1; });
    defineApi(G, "SetArcDirection", 2, [](Call&) -> uint32_t { return 1; });
    defineApi(G, "SetColorAdjustment", 2, [](Call&) -> uint32_t { return 1; });
    defineApi(G, "RectVisible", 2, [](Call&) -> uint32_t { return 1; });
    defineApi(G, "PtVisible", 3, [](Call&) -> uint32_t { return 1; });
    defineApi(G, "ExcludeClipRect", 5, [](Call&) -> uint32_t { return 2; });  // SIMPLEREGION
    defineApi(G, "OffsetClipRgn", 3, [](Call&) -> uint32_t { return 2; });
    defineApi(G, "ExtSelectClipRgn", 3, [](Call& c) -> uint32_t {
        uint32_t fn = apiAddress("gdi32.dll", "SelectClipRgn");
        return fn ? cpu->call(fn, {c.a(0), c.a(1)}) : 2;
    });
    defineApi(G, "GetClipRgn", 2, [](Call&) -> uint32_t { return 0; });
    defineApi(G, "SelectClipPath", 2, [](Call&) -> uint32_t { return 0; });
    defineApi(G, "OffsetRgn", 3, [](Call&) -> uint32_t { return 2; });
    defineApi(G, "SetRectRgn", 5, [](Call&) -> uint32_t { return 1; });
    defineApi(G, "GetCharWidthA", 4, [](Call& c) -> uint32_t {
        for (uint32_t i = c.a(1); i <= c.a(2); i++) mem->wd(c.a(3) + 4 * (i - c.a(1)), 8);
        return 1;
    });
    defineApi(G, "Escape", 5, [](Call&) -> uint32_t { return 0; });
    defineApi(G, "SetAbortProc", 2, [](Call&) -> uint32_t { return 1; });
    defineApi(G, "AbortDoc", 1, [](Call&) -> uint32_t { return 1; });
    defineApi(G, "CreatePatternBrush", 1, [](Call&) -> uint32_t {
        uint32_t fn = apiAddress("gdi32.dll", "CreateSolidBrush");
        return fn ? cpu->call(fn, {0x808080}) : 0;
    });
    defineApi(G, "CreateDIBPatternBrushPt", 2, [](Call&) -> uint32_t {
        uint32_t fn = apiAddress("gdi32.dll", "CreateSolidBrush");
        return fn ? cpu->call(fn, {0x808080}) : 0;
    });
    defineApi(G, "ExtCreatePen", 5, [](Call& c) -> uint32_t {
        uint32_t fn = apiAddress("gdi32.dll", "CreatePen");
        return fn ? cpu->call(fn, {c.a(0) & 0xf, c.a(1), c.a(2) ? mem->rd(c.a(2) + 4) : 0}) : 0;
    });
    for (const char* n : {"PolyBezierTo", "PolylineTo", "ArcTo"}) defineApi(G, n, std::string(n) == "ArcTo" ? 9 : 3, [](Call&) -> uint32_t { return 1; });
    defineApi(G, "PolyDraw", 4, [](Call&) -> uint32_t { return 1; });
    defineApi(G, "CreateMetaFileA", 1, [](Call&) -> uint32_t { return 0; });
    defineApi(G, "CloseMetaFile", 1, [](Call&) -> uint32_t { return 0; });
    defineApi(G, "CopyMetaFileA", 2, [](Call&) -> uint32_t { return 0; });
    defineApi(G, "DeleteMetaFile", 1, [](Call&) -> uint32_t { return 1; });
    defineApi(G, "PlayMetaFile", 2, [](Call&) -> uint32_t { return 1; });
    defineApi(G, "EnumMetaFile", 4, [](Call&) -> uint32_t { return 1; });
    defineApi(G, "PlayMetaFileRecord", 4, [](Call&) -> uint32_t { return 1; });
    defineApi(G, "EnumFontFamiliesA", 4, [](Call&) -> uint32_t { return 1; });

    // ---------------------------------------------------------------- WINMM
    defineApi(W, "timeSetEvent", 5, [](Call& c) -> uint32_t {
        MmTimer t{g_nextMmTimer++, c.a(0), c.a(2), c.a(3), c.a(4), nowMs() + std::max<uint32_t>(c.a(0), 1)};
        g_mmTimers[t.id] = t;
        log("timeSetEvent(%u ms, flags %x) -> %u", c.a(0), c.a(4), t.id);
        return t.id;
    });
    defineApi(W, "timeKillEvent", 1, [](Call& c) -> uint32_t { return g_mmTimers.erase(c.a(0)) ? 0 : 97; });
    (void)k32;
}

}  // namespace emu

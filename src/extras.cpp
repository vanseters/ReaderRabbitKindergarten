// Smaller APIs (from the Clifford port): shared-memory file mappings and other KERNEL32 bits, IMM32,
// printing (WINSPOOL, PrintDlg and the printer DC calls; there is no printer, so printing is cancelled),
// and a few USER32 / GDI32 functions.
#include <algorithm>
#include <cstring>

#include "emu.h"
#include "ui.h"

namespace emu {

struct Mapping : Object {
    uint32_t base = 0, size = 0;
    std::string name;
};
static std::map<std::string, uint32_t> g_namedMappings;  // name -> handle

void registerExtras() {
    const std::string K = "KERNEL32.dll";
    defineApi(K, "GetUserDefaultLangID", 0, [](Call&) -> uint32_t { return 0x0409; });
    defineApi(K, "GetSystemDefaultLangID", 0, [](Call&) -> uint32_t { return 0x0409; });
    defineApi(K, "GetProcessHeap", 0, [](Call&) -> uint32_t { return 0x00a00000u; });
    defineApi(K, "InterlockedExchange", 2, [](Call& c) -> uint32_t {
        uint32_t old = mem->rd(c.a(0));
        mem->wd(c.a(0), c.a(1));
        return old;
    });
    defineApi(K, "VirtualLock", 2, [](Call&) -> uint32_t { return 1; });
    defineApi(K, "OpenProcess", 3, [](Call&) -> uint32_t { return 0xfffffffeu; });
    defineApi(K, "OpenMutexA", 3, [](Call&) -> uint32_t { setLastError(2); return 0; });  // no other copy running

    // File mappings backed by the page file (hFile = -1): shared memory, here just guest memory.
    defineApi(K, "CreateFileMappingA", 6, [](Call& c) -> uint32_t {
        std::string name = c.s(5);
        if (!name.empty()) {
            auto it = g_namedMappings.find(name);
            if (it != g_namedMappings.end()) { setLastError(183); return it->second; }  // ERROR_ALREADY_EXISTS
        }
        if (c.a(0) != 0xffffffffu) log("CreateFileMappingA on a file is not supported");
        auto m = std::make_shared<Mapping>();
        m->size = c.a(4);
        m->name = name;
        m->base = alloc(std::max<uint32_t>(m->size, 16));
        if (!m->base) { setLastError(8); return 0; }
        uint32_t h = addHandle(m, HType::Other);
        if (!name.empty()) g_namedMappings[name] = h;
        setLastError(0);
        return h;
    });
    defineApi(K, "OpenFileMappingA", 3, [](Call& c) -> uint32_t {
        auto it = g_namedMappings.find(c.s(2));
        if (it == g_namedMappings.end()) { setLastError(2); return 0; }
        return it->second;
    });
    auto mapView = [](Call& c) -> uint32_t {
        auto m = handleAs<Mapping>(c.a(0));
        if (!m) { setLastError(6); return 0; }
        return m->base + c.a(3);
    };
    defineApi(K, "MapViewOfFile", 5, mapView);
    defineApi(K, "MapViewOfFileEx", 6, mapView);
    defineApi(K, "UnmapViewOfFile", 1, [](Call&) -> uint32_t { return 1; });

    // ---- IMM32: no input method
    const std::string I = "IMM32.dll";
    defineApi(I, "ImmIsIME", 1, [](Call&) -> uint32_t { return 0; });
    defineApi(I, "ImmGetContext", 1, [](Call&) -> uint32_t { return 0; });
    defineApi(I, "ImmReleaseContext", 2, [](Call&) -> uint32_t { return 1; });
    defineApi(I, "ImmGetCompositionStringA", 4, [](Call&) -> uint32_t { return 0; });
    defineApi(I, "ImmSetConversionStatus", 3, [](Call&) -> uint32_t { return 0; });
    defineApi(I, "ImmGetConversionStatus", 3, [](Call& c) -> uint32_t {
        if (c.a(1)) mem->wd(c.a(1), 0);
        if (c.a(2)) mem->wd(c.a(2), 0);
        return 0;
    });
    defineApi(I, "ImmSetOpenStatus", 2, [](Call&) -> uint32_t { return 0; });

    // ---- printing: no printers
    const std::string W = "WINSPOOL.DRV";
    defineApi(W, "EnumPrintersA", 7, [](Call& c) -> uint32_t {
        if (c.a(5)) mem->wd(c.a(5), 0);  // pcbNeeded
        if (c.a(6)) mem->wd(c.a(6), 0);  // pcReturned
        return 1;
    });
    defineApi(W, "OpenPrinterA", 3, [](Call& c) -> uint32_t { if (c.a(1)) mem->wd(c.a(1), 0); setLastError(1801); return 0; });
    defineApi(W, "ClosePrinter", 1, [](Call&) -> uint32_t { return 1; });
    defineApi(W, "DocumentPropertiesA", 6, [](Call&) -> uint32_t { return (uint32_t)-1; });
    defineApi("comdlg32.dll", "PrintDlgA", 1, [](Call&) -> uint32_t { return 0; });  // cancelled
    const std::string G = "GDI32.dll";
    defineApi(G, "CreateDCA", 4, [](Call& c) -> uint32_t {
        std::string drv = dos::upper(c.s(0));
        if (drv == "DISPLAY") return ui::dcCreateForWindow(0, false, false);
        return 0;  // printers
    });
    defineApi(G, "StartDocA", 2, [](Call&) -> uint32_t { return (uint32_t)-1; });
    defineApi(G, "EndDoc", 1, [](Call&) -> uint32_t { return (uint32_t)-1; });
    defineApi(G, "StartPage", 1, [](Call&) -> uint32_t { return (uint32_t)-1; });
    defineApi(G, "EndPage", 1, [](Call&) -> uint32_t { return (uint32_t)-1; });
    defineApi(G, "EnumFontFamiliesExA", 5, [](Call& c) -> uint32_t {
        // (hdc, LOGFONTA*, proc, lParam, flags): the families we can draw (the game's own fonts included)
        std::string want = c.a(1) ? mem->str(c.a(1) + 28, 32) : "";
        uint32_t elf = alloc(188), tm = alloc(96);  // ENUMLOGFONTEXA, NEWTEXTMETRICEXA
        uint32_t ret = 1;
        for (auto& fam : ui::fontFamilies()) {
            if (!want.empty() && dos::upper(want) != dos::upper(fam)) continue;
            memset(mem->ptr(elf), 0, 188);
            memset(mem->ptr(tm), 0, 96);
            mem->wd(elf + 0, (uint32_t)-16);
            mem->wd(elf + 16, 400);
            mem->wb(elf + 23, 0);  // ANSI_CHARSET
            mem->wb(elf + 27, 0x22);
            mem->wstr(elf + 28, fam.substr(0, 31));
            mem->wstr(elf + 60, fam.substr(0, 63));
            mem->wstr(elf + 124, "Regular");
            mem->wstr(elf + 156, "Western");
            mem->wd(tm + 0, 16);
            mem->wd(tm + 4, 13);
            mem->wd(tm + 8, 3);
            mem->wd(tm + 28, 400);
            ret = cpu->call(c.a(2), {elf, tm, 4 /* TRUETYPE_FONTTYPE */, c.a(3)});
            if (!ret) break;
        }
        free(elf);
        free(tm);
        return ret;
    });

    const std::string U = "USER32.dll";
    defineApi(U, "GetKeyboardLayout", 1, [](Call&) -> uint32_t { return 0x04090409; });
    defineApi(U, "SetSysColors", 3, [](Call&) -> uint32_t { return 1; });
    defineApi(U, "CreateCursor", 7, [](Call& c) -> uint32_t {
        return ui::createCursor(c.i(1), c.i(2), c.i(3), c.i(4), c.a(5), c.a(6));
    });
    defineApi(U, "DrawTextExA", 6, [](Call& c) -> uint32_t {
        // same as DrawTextA (the DRAWTEXTPARAMS margins and tab stops are not used by the game)
        static uint32_t drawText = apiAddress("USER32.dll", "DrawTextA");
        return cpu->call(drawText, {c.a(0), c.a(1), c.a(2), c.a(3), c.a(4) & 0xffff});
    });
}

}  // namespace emu

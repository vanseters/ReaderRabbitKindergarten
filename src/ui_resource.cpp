// Resource lookup for USER/GDI: the given module first, then the EXE and every loaded DLL (the game keeps
// its dialogs, menus, strings and bitmaps in LANGUAGE.DLL but sometimes passes its own instance handle).
#include "emu.h"
#include "ui.h"

namespace ui {

std::vector<uint8_t> loadResource(uint32_t hInst, uint32_t type, uint32_t name) {
    std::vector<uint8_t> out;
    auto tryModule = [&](uint32_t h) -> bool {
        uint32_t size = 0;
        uint32_t p = h ? emu::findResource(h, type, name, &size) : 0;
        if (!p || !emu::mem->valid(p, size)) return false;
        out.assign(emu::mem->ptr(p), emu::mem->ptr(p) + size);
        return true;
    };
    if (tryModule(hInst)) return out;
    for (uint32_t h : emu::moduleHandles())
        if (h != hInst && tryModule(h)) return out;
    return out;
}

std::string resName(uint32_t name) {
    if (name < 0x10000) return "#" + std::to_string(name);
    return "\"" + emu::mem->str(name, 256) + "\"";
}

}  // namespace ui

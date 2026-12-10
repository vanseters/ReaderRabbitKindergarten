// ADVAPI32 registry (in memory) and WINMM timing/device queries.
#include <cstdlib>

#include <cstring>
#include <algorithm>

#include "emu.h"
#include "host.h"
#include "vfs.h"

namespace emu {

static std::string dos_upper(const std::string& s) { return dos::upper(s); }

struct RegValue {
    uint32_t type;
    std::vector<uint8_t> data;
};
static std::map<std::string, std::map<std::string, RegValue>> g_reg;  // key path (upper) -> values

struct KeyObj : Object {
    std::string path;
};

static void setSz(const std::string& key, const std::string& name, const std::string& v) {
    RegValue r{1, std::vector<uint8_t>(v.begin(), v.end())};
    r.data.push_back(0);
    g_reg[dos_upper(key)][dos_upper(name)] = r;
}
static void setDword(const std::string& key, const std::string& name, uint32_t v) {
    RegValue r{4, std::vector<uint8_t>(4)};
    memcpy(r.data.data(), &v, 4);
    g_reg[dos_upper(key)][dos_upper(name)] = r;
}

// The game keeps no settings in the registry (it falls back to its built-in defaults).
static void seedRegistry() {
    (void)setSz;
    (void)setDword;
}

static std::string rootName(uint32_t h) {
    switch (h) {
        case 0x80000000u: return "HKCR";
        case 0x80000001u: return "HKCU";
        case 0x80000002u: return "HKLM";
        case 0x80000003u: return "HKU";
    }
    if (auto k = handleAs<KeyObj>(h)) return k->path;
    return "";
}

void registerAdvapi32() {
    seedRegistry();
    const std::string A = "ADVAPI32.dll";
    auto open = [](Call& c, uint32_t outArg, bool create) -> uint32_t {
        std::string root = rootName(c.a(0));
        if (root.empty()) return 6;
        std::string path = dos_upper(root + "\\" + c.s(1));
        if (!create && !g_reg.count(path)) { log("RegOpenKey(%s): not found", path.c_str()); return 2; }
        g_reg[path];
        auto k = std::make_shared<KeyObj>();
        k->path = path;
        mem->wd(c.a(outArg), addHandle(k, HType::RegKey));
        return 0;
    };
    defineApi(A, "RegCreateKeyExA", 9, [open](Call& c) -> uint32_t {
        uint32_t r = open(c, 7, true);
        if (!r && c.a(8)) mem->wd(c.a(8), 2);  // REG_OPENED_EXISTING_KEY
        return r;
    });
    defineApi(A, "RegOpenKeyExA", 5, [open](Call& c) -> uint32_t { return open(c, 4, false); });
    defineApi(A, "RegCloseKey", 1, [](Call& c) -> uint32_t { closeHandle(c.a(0)); return 0; });
    defineApi(A, "RegQueryValueExA", 6, [](Call& c) -> uint32_t {
        auto k = handleAs<KeyObj>(c.a(0));
        if (!k) return 6;
        auto& vals = g_reg[k->path];
        auto it = vals.find(dos_upper(c.s(1)));
        if (it == vals.end()) return 2;
        if (c.a(3)) mem->wd(c.a(3), it->second.type);
        uint32_t need = (uint32_t)it->second.data.size();
        if (c.a(5)) {
            uint32_t cap = mem->rd(c.a(5));
            mem->wd(c.a(5), need);
            if (c.a(4)) {
                if (cap < need) return 234;  // ERROR_MORE_DATA
                mem->write(c.a(4), it->second.data.data(), need);
            }
        }
        return 0;
    });
    defineApi(A, "RegSetValueExA", 6, [](Call& c) -> uint32_t {
        auto k = handleAs<KeyObj>(c.a(0));
        if (!k) return 6;
        RegValue v{c.a(3), std::vector<uint8_t>(c.a(5))};
        mem->read(c.a(4), v.data.data(), c.a(5));
        g_reg[k->path][dos_upper(c.s(1))] = v;
        return 0;
    });
}

uint64_t nowMs() { return host::ticks(); }

void registerWinmm() {
    const std::string W = "WINMM.dll";
    defineApi(W, "timeGetTime", 0, [](Call&) -> uint32_t { return (uint32_t)nowMs(); });
    defineApi(W, "timeBeginPeriod", 1, [](Call&) -> uint32_t { return 0; });
    defineApi(W, "timeEndPeriod", 1, [](Call&) -> uint32_t { return 0; });
    defineApi(W, "timeGetDevCaps", 2, [](Call& c) -> uint32_t { mem->wd(c.a(0), 1); mem->wd(c.a(0) + 4, 1000000); return 0; });
    defineApi(W, "waveOutGetNumDevs", 0, [](Call&) -> uint32_t { return 1; });
    defineApi(W, "waveOutGetDevCapsA", 3, [](Call& c) -> uint32_t {
        uint32_t p = c.a(1);
        memset(mem->ptr(p), 0, std::min<uint32_t>(c.a(2), 52));
        if (c.a(2) >= 52) {
            mem->ww(p, 1);
            mem->ww(p + 2, 1);
            mem->wd(p + 4, 0x0400);
            mem->wstr(p + 8, "Wave Out");
            mem->wd(p + 40, 0xfff);  // all PCM formats
            mem->ww(p + 44, 2);
            mem->wd(p + 48, 0x0c);   // WAVECAPS_VOLUME | WAVECAPS_LRVOLUME
        }
        return 0;
    });
    defineApi(W, "midiOutGetNumDevs", 0, [](Call&) -> uint32_t { return 0; });
    defineApi(W, "mciSendCommandA", 4, [](Call&) -> uint32_t { return 274; });  // MCIERR_DEVICE_NOT_INSTALLED
    defineApi(W, "mciSendStringA", 4, [](Call&) -> uint32_t { return 274; });
    defineApi(W, "mciGetErrorStringA", 3, [](Call& c) -> uint32_t { if (c.a(2)) mem->wstr(c.a(1), ""); return 1; });
    defineApi(W, "sndPlaySoundA", 2, [](Call&) -> uint32_t { return 1; });
    defineApi(W, "PlaySoundA", 3, [](Call&) -> uint32_t { return 1; });
}

}  // namespace emu

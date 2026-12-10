// PE loader for the EXE and its DLLs: sections, base relocations, imports, exports, resources,
// LoadLibrary / GetProcAddress, and DllMain calls.
#include <algorithm>
#include <cstring>
#include <fstream>
#include <list>

#include "emu.h"
#include "vfs.h"

namespace emu {

static std::list<Module> g_dlls;  // loaded real DLLs (stable addresses)
static std::map<std::string, Module> g_native;  // native pseudo modules by lowercase name
static std::vector<std::string> g_searchPath;
static std::vector<Module*> g_pendingInit;
static bool g_processStarted = false;

static std::string lower(std::string s) {
    for (auto& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

static std::string baseName(const std::string& path) {
    std::string n = lower(path);
    size_t sl = n.find_last_of("\\/:");
    if (sl != std::string::npos) n = n.substr(sl + 1);
    if (n.find('.') == std::string::npos) n += ".dll";
    return n;
}

void setDllSearchPath(const std::vector<std::string>& dosDirs) { g_searchPath = dosDirs; }

// DLLs that are implemented natively by this runtime.
static bool isNativeDll(const std::string& n) {
    static const char* names[] = {"kernel32.dll", "user32.dll", "gdi32.dll", "advapi32.dll", "winmm.dll", "comdlg32.dll",
                                  "msvcrt.dll", "mss32.dll", "ddraw.dll", "imm32.dll", "winspool.drv", "shell32.dll",
                                  "version.dll", "ntdll.dll", "dsound.dll", "ole32.dll"};
    for (auto k : names) if (n == k) return true;
    return false;
}

static Module* nativeModule(const std::string& n) {
    auto it = g_native.find(n);
    if (it != g_native.end()) return &it->second;
    Module m;
    m.name = n;
    m.native = true;
    m.base = 0x7f000000u - 0x10000u * (uint32_t)g_native.size();  // pseudo handle (outside guest memory)
    m.path = "C:\\WINDOWS\\SYSTEM\\" + dos::upper(n);
    return &(g_native[n] = m);
}

Module* moduleByHandle(uint32_t h) {
    if (h == 0 || h == g_image.base) return &g_image;
    for (auto& m : g_dlls) if (m.base == h) return &m;
    for (auto& kv : g_native) if (kv.second.base == h) return &kv.second;
    return nullptr;
}

uint32_t moduleHandle(const std::string& name) {
    std::string n = baseName(name);
    if (n == g_image.name) return g_image.base;
    for (auto& m : g_dlls) if (m.name == n) return m.base;
    if (isNativeDll(n)) return nativeModule(n)->base;
    return 0;
}

// ------------------------------------------------------------------------------------------ exports
static uint32_t exportAddress(const Module& m, const std::string& want) {
    if (m.native) return apiAddress(m.name, want);
    uint32_t base = m.base;
    uint32_t pe = base + mem->rd(base + 0x3c);
    uint32_t dirRva = mem->rd(pe + 24 + 96), dirSize = mem->rd(pe + 24 + 100);
    if (!dirRva) return 0;
    uint32_t dir = base + dirRva;
    uint32_t ordBase = mem->rd(dir + 16), nFuncs = mem->rd(dir + 20), nNames = mem->rd(dir + 24);
    uint32_t funcs = base + mem->rd(dir + 28), names = base + mem->rd(dir + 32), ords = base + mem->rd(dir + 36);
    uint32_t idx = 0xffffffffu;
    if (!want.empty() && want[0] == '#') {
        uint32_t o = (uint32_t)std::stoul(want.substr(1));
        if (o >= ordBase && o - ordBase < nFuncs) idx = o - ordBase;
    } else {
        for (uint32_t i = 0; i < nNames; i++)
            if (mem->str(base + mem->rd(names + 4 * i)) == want) { idx = mem->rw(ords + 2 * i); break; }
    }
    if (idx == 0xffffffffu || idx >= nFuncs) return 0;
    uint32_t rva = mem->rd(funcs + 4 * idx);
    if (!rva) return 0;
    if (rva >= dirRva && rva < dirRva + dirSize) {  // forwarder "DLL.Name"
        std::string fwd = mem->str(base + rva);
        size_t dot = fwd.find('.');
        if (dot == std::string::npos) return 0;
        uint32_t h = loadLibrary(fwd.substr(0, dot));
        return h ? getProcAddress(h, fwd.substr(dot + 1)) : 0;
    }
    return base + rva;
}

uint32_t getProcAddress(uint32_t h, const std::string& name) {
    Module* m = moduleByHandle(h);
    if (!m) return 0;
    return exportAddress(*m, name);
}

// ------------------------------------------------------------------------------------------ loading
static bool resolveImports(Module& m, std::string& err);

static bool mapImage(Module& m, const std::vector<uint8_t>& d, bool isExe, std::string& err) {
    auto rd16 = [&](size_t o) -> uint32_t { return o + 2 <= d.size() ? d[o] | (d[o + 1] << 8) : 0; };
    auto rd32 = [&](size_t o) -> uint32_t { return o + 4 <= d.size() ? rd16(o) | (rd16(o + 2) << 16) : 0; };
    if (rd16(0) != 0x5a4d) { err = "not an EXE or DLL"; return false; }
    uint32_t pe = rd32(0x3c);
    if (rd32(pe) != 0x4550) { err = "not a PE file"; return false; }
    uint32_t nsec = rd16(pe + 6), optSize = rd16(pe + 20);
    uint32_t opt = pe + 24;
    uint32_t prefBase = rd32(opt + 28);
    uint32_t imageSize = (rd32(opt + 56) + 0xfff) & ~0xfffu;
    uint32_t hdrSize = rd32(opt + 60);
    uint32_t base = prefBase;
    uint32_t raw = 0;
    if (isExe) {
        if (prefBase != IMAGE_BASE) { err = "unexpected image base"; return false; }
    } else {
        // DLLs live in the guest heap; relocate unless the preferred base happens to be usable (it never is here)
        raw = alloc(imageSize + 0x10000);
        if (!raw) { err = "out of memory loading DLL"; return false; }
        base = (raw + 0xffff) & ~0xffffu;
    }
    if (!mem->valid(base, imageSize)) { err = "image does not fit in memory"; return false; }
    memset(mem->ptr(base), 0, imageSize);
    memcpy(mem->ptr(base), d.data(), std::min<size_t>(hdrSize, d.size()));
    uint32_t sec = opt + optSize;
    for (uint32_t i = 0; i < nsec; i++, sec += 40) {
        uint32_t vsize = rd32(sec + 8), va = rd32(sec + 12), rsize = rd32(sec + 16), roff = rd32(sec + 20);
        uint32_t n = std::min(rsize, vsize ? std::max(vsize, rsize) : rsize);
        if (roff + n > d.size()) n = (uint32_t)(d.size() > roff ? d.size() - roff : 0);
        if (va + n > imageSize) n = imageSize > va ? imageSize - va : 0;
        memcpy(mem->ptr(base + va), d.data() + roff, n);
    }
    // base relocations
    int32_t delta = (int32_t)(base - prefBase);
    uint32_t relRva = rd32(opt + 96 + 40), relSize = rd32(opt + 96 + 44);
    if (delta && relRva) {
        uint32_t p = base + relRva, end = p + relSize;
        while (p + 8 <= end) {
            uint32_t page = mem->rd(p), blk = mem->rd(p + 4);
            if (blk < 8) break;
            for (uint32_t k = 8; k < blk; k += 2) {
                uint16_t e = mem->rw(p + k);
                uint32_t a = base + page + (e & 0xfff);
                switch (e >> 12) {
                    case 3: mem->wd(a, mem->rd(a) + (uint32_t)delta); break;  // HIGHLOW
                    case 2: mem->ww(a, (uint16_t)(mem->rw(a) + (uint16_t)delta)); break;
                    case 1: mem->ww(a, (uint16_t)(mem->rw(a) + (uint16_t)((uint32_t)delta >> 16))); break;
                    default: break;
                }
            }
            p += blk;
        }
    } else if (delta) {
        err = "DLL has no relocations";
        return false;
    }
    mem->wd(base + mem->rd(base + 0x3c) + 24 + 28, base);  // ImageBase in the mapped header
    m.base = base;
    m.size = imageSize;
    m.entry = rd32(opt + 16) ? base + rd32(opt + 16) : 0;
    m.rsrc = rd32(opt + 96 + 16) ? base + rd32(opt + 96 + 16) : 0;
    m.isExe = isExe;
    return true;
}

static bool resolveImports(Module& m, std::string& err) {
    uint32_t base = m.base;
    uint32_t pe = base + mem->rd(base + 0x3c);
    uint32_t impRva = mem->rd(pe + 24 + 96 + 8);
    if (!impRva) return true;
    for (uint32_t desc = base + impRva;; desc += 20) {
        uint32_t ilt = mem->rd(desc), nameRva = mem->rd(desc + 12), iat = mem->rd(desc + 16);
        if (!nameRva) break;
        std::string dll = mem->str(base + nameRva);
        if (!ilt) ilt = iat;
        uint32_t h = loadLibrary(dll);
        Module* dm = h ? moduleByHandle(h) : nullptr;
        if (!dm) log("import from missing DLL %s (by %s)", dll.c_str(), m.name.c_str());
        for (uint32_t k = 0;; k++) {
            uint32_t e = mem->rd(base + ilt + 4 * k);
            if (!e) break;
            std::string name = (e & 0x80000000u) ? ("#" + std::to_string(e & 0xffff)) : mem->str(base + e + 2);
            uint32_t a = dm ? exportAddress(*dm, name) : 0;
            if (!a) {
                std::string full = dll + "!" + name;
                log("unimplemented import %s (by %s)", full.c_str(), m.name.c_str());
                a = defineThunk(full, 0, [full](Call& c) -> uint32_t {
                    c.c.fault = "call to unimplemented " + full;
                    return 0;
                });
            }
            mem->wd(base + iat + 4 * k, a);
        }
    }
    (void)err;
    return true;
}

static bool readFile(const std::string& hostPath, std::vector<uint8_t>& d) {
    std::ifstream f(hostPath, std::ios::binary);
    if (!f) return false;
    d.assign(std::istreambuf_iterator<char>(f), {});
    return true;
}

bool loadPE(const std::string& hostPath, const std::string& dosPath, std::string& err) {
    std::vector<uint8_t> d;
    if (!readFile(hostPath, d)) { err = "cannot open " + hostPath; return false; }
    g_image = Module();
    g_image.name = baseName(dosPath);
    g_image.path = dosPath;
    if (!mapImage(g_image, d, true, err)) return false;
    return resolveImports(g_image, err);
}

static void callDllMain(Module& m, uint32_t reason) {
    if (!m.entry || m.native) return;
    log("DllMain %s reason %u", m.name.c_str(), reason);
    uint32_t r = cpu->call(m.entry, {m.base, reason, 0});
    if (!r && reason == 1) log("DllMain of %s failed", m.name.c_str());
}

void runDllEntryPoints() {
    g_processStarted = true;
    auto pending = g_pendingInit;
    g_pendingInit.clear();
    for (Module* m : pending) callDllMain(*m, 1);
}

uint32_t loadLibrary(const std::string& name) {
    std::string n = baseName(name);
    if (n == g_image.name) return g_image.base;
    for (auto& m : g_dlls) if (m.name == n) { m.refs++; return m.base; }
    if (isNativeDll(n)) return nativeModule(n)->base;
    // find the file: as given, then in the search path
    std::vector<std::string> candidates;
    if (name.find('\\') != std::string::npos || name.find(':') != std::string::npos) candidates.push_back(name);
    for (auto& d : g_searchPath) candidates.push_back(d + "\\" + n);
    std::string dosPath, hostPath;
    for (auto& cnd : candidates) {
        if (dos::g_vfs.exists(cnd) && !dos::g_vfs.isDir(cnd)) { dosPath = dos::g_vfs.absolute(cnd); hostPath = dos::g_vfs.toHost(cnd); break; }
    }
    if (hostPath.empty()) { log("LoadLibrary(%s): not found", name.c_str()); return 0; }
    std::vector<uint8_t> d;
    if (!readFile(hostPath, d)) return 0;
    g_dlls.emplace_back();
    Module& m = g_dlls.back();
    m.name = n;
    m.path = dosPath;
    std::string err;
    if (!mapImage(m, d, false, err)) {
        log("LoadLibrary(%s): %s", name.c_str(), err.c_str());
        g_dlls.pop_back();
        return 0;
    }
    log("loaded %s at %08x", dosPath.c_str(), m.base);
    resolveImports(m, err);
    if (g_processStarted) callDllMain(m, 1);
    else g_pendingInit.push_back(&m);
    return m.base;
}

void freeLibrary(uint32_t h) {
    for (auto& m : g_dlls)
        if (m.base == h && --m.refs <= 0) m.refs = 1;  // DLLs stay loaded (keeps resource pointers valid)
}

// ------------------------------------------------------------------------------------------ resources
static bool nameMatches(uint32_t rsrcRoot, uint32_t entryName, const std::string& want) {
    uint32_t s = rsrcRoot + (entryName & 0x7fffffff);
    uint16_t len = mem->rw(s);
    if (len != want.size()) return false;
    for (uint16_t i = 0; i < len; i++) {
        uint16_t ch = mem->rw(s + 2 + 2 * i);
        if (toupper(ch < 256 ? ch : '?') != toupper((unsigned char)want[i])) return false;
    }
    return true;
}

// Finds an entry by id or by (upper-case) name; returns the entry's offset field or 0xffffffff.
static uint32_t rsrcEntry(uint32_t root, uint32_t dir, uint32_t id, const std::string& name) {
    uint32_t nNamed = mem->rw(dir + 12), nId = mem->rw(dir + 14);
    for (uint32_t i = 0; i < nNamed + nId; i++) {
        uint32_t e = dir + 16 + 8 * i;
        uint32_t n = mem->rd(e);
        if (name.empty()) { if (!(n & 0x80000000u) && n == id) return mem->rd(e + 4); }
        else if ((n & 0x80000000u) && nameMatches(root, n, name)) return mem->rd(e + 4);
    }
    return 0xffffffffu;
}

std::vector<uint32_t> moduleHandles() {
    std::vector<uint32_t> v;
    if (g_image.base) v.push_back(g_image.base);
    for (auto& m : g_dlls) if (!m.native) v.push_back(m.base);
    return v;
}

uint32_t findResource(uint32_t hModule, uint32_t type, uint32_t name, uint32_t* size) {
    Module* m = moduleByHandle(hModule);
    if (!m || !m->rsrc) return 0;
    uint32_t root = m->rsrc;
    auto key = [](uint32_t v, uint32_t& id, std::string& s) {
        if (v < 0x10000) { id = v; s.clear(); return; }
        s = dos::upper(mem->str(v));
        if (!s.empty() && s[0] == '#') { id = (uint32_t)atoi(s.c_str() + 1); s.clear(); }
    };
    uint32_t tid = 0, nid = 0;
    std::string ts, ns;
    key(type, tid, ts);
    key(name, nid, ns);
    uint32_t t = rsrcEntry(root, root, tid, ts);
    if (t == 0xffffffffu || !(t & 0x80000000u)) return 0;
    uint32_t n = rsrcEntry(root, root + (t & 0x7fffffff), nid, ns);
    if (n == 0xffffffffu) return 0;
    uint32_t leaf = n;
    if (leaf & 0x80000000u) {
        uint32_t ldir = root + (leaf & 0x7fffffff);
        if (mem->rw(ldir + 12) + mem->rw(ldir + 14) == 0) return 0;
        leaf = mem->rd(ldir + 16 + 4);
        if (leaf & 0x80000000u) return 0;
    }
    uint32_t de = root + leaf;
    if (size) *size = mem->rd(de + 4);
    return m->base + mem->rd(de);
}

}  // namespace emu

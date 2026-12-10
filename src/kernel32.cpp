// KERNEL32: process, modules, memory, files, strings, time.
#include <algorithm>
#include <cctype>
#include <filesystem>

#include "emu.h"
#include "vfs.h"

namespace fs = std::filesystem;

namespace emu {

void setLastError(uint32_t e) { mem->wd(TEB_ADDR + 0x34, e); }

struct FileObj : Object {
    int vh = -1;      // dos::Vfs handle, or -1 for std streams
    int stdNo = -1;
};
static uint32_t g_stdHandles[3];

[[maybe_unused]] static bool wildMatch(const char* p, const char* s) {
    if (!*p) return !*s;
    if (*p == '*') return wildMatch(p + 1, s) || (*s && wildMatch(p, s + 1));
    if (!*s) return false;
    if (*p == '?' || toupper((unsigned char)*p) == toupper((unsigned char)*s)) return wildMatch(p + 1, s + 1);
    return false;
}

[[maybe_unused]] static void fillFindData(uint32_t fd, const std::string& hostPath, const std::string& name) {
    std::error_code ec;
    bool dir = fs::is_directory(hostPath, ec);
    uint64_t size = dir ? 0 : fs::file_size(hostPath, ec);
    memset(mem->ptr(fd), 0, 320);
    mem->wd(fd, dir ? 0x10 : 0x20);
    // fixed timestamp: 1998-03-21
    for (int t = 0; t < 3; t++) { mem->wd(fd + 4 + 8 * t, 0x8e2c5000); mem->wd(fd + 8 + 8 * t, 0x01bd54d8); }
    mem->wd(fd + 28, (uint32_t)(size >> 32));
    mem->wd(fd + 32, (uint32_t)size);
    mem->wstr(fd + 44, name.substr(0, 259));
    std::string alt = dos::upper(name);
    if (alt.size() <= 12) mem->wstr(fd + 304, alt);
}

static int ctype1(unsigned c) {
    int t = 0;
    if (c < 0x80) {
        if (isupper((int)c)) t |= 0x001 | 0x100;
        if (islower((int)c)) t |= 0x002 | 0x100;
        if (isdigit((int)c)) t |= 0x004;
        if (isspace((int)c)) t |= 0x008;
        if (ispunct((int)c)) t |= 0x010;
        if (iscntrl((int)c)) t |= 0x020;
        if (c == ' ' || c == '\t') t |= 0x040;
        if (isxdigit((int)c)) t |= 0x080;
    } else if (c >= 0xc0 && c <= 0xff && c != 0xd7 && c != 0xf7) {
        t |= 0x100 | (c < 0xe0 ? 0x001 : 0x002);
    } else if (c >= 0xa0 && c < 0xc0) t |= 0x010;
    else if (c >= 0x80 && c < 0xa0) t |= 0x020;
    return t;
}

static unsigned mapCase(unsigned c, bool up) {
    if (c < 0x80) return up ? (unsigned)toupper((int)c) : (unsigned)tolower((int)c);
    if (up && c >= 0xe0 && c <= 0xfe && c != 0xf7) return c - 0x20;
    if (!up && c >= 0xc0 && c <= 0xde && c != 0xd7) return c + 0x20;
    return c;
}

// VirtualAlloc reservations (64 KB aligned blocks of the guest heap) with per-page commit state
struct VirtRegion {
    uint32_t base = 0, raw = 0, size = 0;
    std::vector<bool> committed;
};
static std::map<uint32_t, VirtRegion> g_virt;

static VirtRegion* virtFind(uint32_t a) {
    auto it = g_virt.upper_bound(a);
    if (it == g_virt.begin()) return nullptr;
    --it;
    return a < it->second.base + it->second.size ? &it->second : nullptr;
}

// MEMORY_BASIC_INFORMATION for an address: VirtualAlloc regions, the EXE image, or other committed memory
static uint32_t virtQuery(uint32_t addr, uint32_t out, uint32_t len) {
    if (len < 28) return 0;
    uint32_t page = addr & ~0xfffu;
    memset(mem->ptr(out), 0, 28);
    mem->wd(out + 0, page);
    if (VirtRegion* v = virtFind(addr)) {
        uint32_t i = (page - v->base) >> 12, n = (uint32_t)v->committed.size();
        bool st = v->committed[i];
        uint32_t j = i;
        while (j < n && v->committed[j] == st) j++;
        mem->wd(out + 4, v->base);
        mem->wd(out + 8, 0x04);
        mem->wd(out + 12, (j - i) << 12);
        mem->wd(out + 16, st ? 0x1000 : 0x2000);  // MEM_COMMIT / MEM_RESERVE
        mem->wd(out + 20, st ? 0x04 : 0);
        mem->wd(out + 24, 0x20000);               // MEM_PRIVATE
        return 28;
    }
    if (addr >= g_image.base && addr < g_image.base + g_image.size) {
        mem->wd(out + 4, g_image.base);
        mem->wd(out + 8, 0x80);
        mem->wd(out + 12, g_image.base + g_image.size - page);
        mem->wd(out + 16, 0x1000);
        mem->wd(out + 20, 0x04);
        mem->wd(out + 24, 0x1000000);  // MEM_IMAGE
        return 28;
    }
    if (addr >= MEM_SIZE) {
        mem->wd(out + 12, 0x10000);
        mem->wd(out + 16, 0x10000);  // MEM_FREE
        mem->wd(out + 20, 0x01);
        return 28;
    }
    // other guest memory (stack, heap blocks): one committed page
    mem->wd(out + 4, page);
    mem->wd(out + 8, 0x04);
    mem->wd(out + 12, 0x1000);
    mem->wd(out + 16, 0x1000);
    mem->wd(out + 20, 0x04);
    mem->wd(out + 24, 0x20000);
    return 28;
}

void registerKernel32Ext();

void registerKernel32() {
    const std::string K = "KERNEL32.dll";
    for (int i = 0; i < 3; i++) {
        auto f = std::make_shared<FileObj>();
        f->stdNo = i;
        g_stdHandles[i] = addHandle(f, HType::File);
    }
    // ---------------------------------------------------------------- process
    defineApi(K, "GetVersion", 0, [](Call&) -> uint32_t { return 0xC3B60004u; });  // Windows 95 (4.0.950)
    defineApi(K, "GetCommandLineA", 0, [](Call&) -> uint32_t { return SCRATCH; });
    defineApi(K, "GetStartupInfoA", 1, [](Call& c) -> uint32_t {
        memset(mem->ptr(c.a(0)), 0, 68);
        mem->wd(c.a(0), 68);
        return 0;
    });
    defineApi(K, "GetModuleHandleA", 1, [](Call& c) -> uint32_t {
        if (!c.a(0)) return g_image.base;
        uint32_t h = moduleHandle(c.s(0));
        if (!h) setLastError(126);
        return h;
    });
    defineApi(K, "GetModuleFileNameA", 3, [](Call& c) -> uint32_t {
        Module* m = moduleByHandle(c.a(0));
        std::string p = m ? m->path : g_image.path;
        uint32_t n = c.a(2);
        if (!n) return 0;
        std::string t = p.substr(0, n - 1);
        mem->wstr(c.a(1), t);
        return (uint32_t)t.size();
    });
    defineApi(K, "LoadLibraryA", 1, [](Call& c) -> uint32_t {
        uint32_t h = loadLibrary(c.s(0));
        log("LoadLibraryA(%s) -> %08x", c.s(0).c_str(), h);
        if (!h) setLastError(126);
        return h;
    });
    defineApi(K, "LoadLibraryExA", 3, [](Call& c) -> uint32_t {
        uint32_t h = loadLibrary(c.s(0));
        if (!h) setLastError(126);
        return h;
    });
    defineApi(K, "FreeLibrary", 1, [](Call& c) -> uint32_t { freeLibrary(c.a(0)); return 1; });
    defineApi(K, "GetProcAddress", 2, [](Call& c) -> uint32_t {
        std::string name = c.a(1) < 0x10000 ? "#" + std::to_string(c.a(1)) : c.s(1);
        uint32_t a = getProcAddress(c.a(0), name);
        Module* m = moduleByHandle(c.a(0));
        if (!a) log("GetProcAddress(%s, %s) -> not available", m ? m->name.c_str() : "?", name.c_str());
        return a;
    });
    defineApi(K, "FindResourceA", 3, [](Call& c) -> uint32_t {
        uint32_t size = 0;
        uint32_t a = findResource(c.a(0), c.a(2), c.a(1), &size);
        if (!a) return 0;
        // the handle is the address of a small record: data address, size
        uint32_t rec = alloc(8);
        mem->wd(rec, a);
        mem->wd(rec + 4, size);
        return rec;
    });
    defineApi(K, "LoadResource", 2, [](Call& c) -> uint32_t { return c.a(1) ? mem->rd(c.a(1)) : 0; });
    defineApi(K, "SizeofResource", 2, [](Call& c) -> uint32_t { return c.a(1) ? mem->rd(c.a(1) + 4) : 0; });
    defineApi(K, "LockResource", 1, [](Call& c) -> uint32_t { return c.a(0); });
    defineApi(K, "FreeResource", 1, [](Call&) -> uint32_t { return 0; });
    defineApi(K, "GetCurrentProcess", 0, [](Call&) -> uint32_t { return 0xffffffffu; });
    defineApi(K, "GetCurrentProcessId", 0, [](Call&) -> uint32_t { return 1; });
    defineApi(K, "ExitProcess", 1, [](Call& c) -> uint32_t {
        requestQuit((int)c.a(0));
        c.c.halted = true;
        return 0;
    });
    defineApi(K, "TerminateProcess", 2, [](Call& c) -> uint32_t {
        requestQuit((int)c.a(1));
        c.c.halted = true;
        return 1;
    });
    defineApi(K, "GetSystemDirectoryA", 2, [](Call& c) -> uint32_t {
        std::string s = "C:\\WINDOWS\\SYSTEM";
        if (c.a(1) <= s.size()) return (uint32_t)s.size() + 1;
        mem->wstr(c.a(0), s);
        return (uint32_t)s.size();
    });
    defineApi(K, "GetLastError", 0, [](Call&) -> uint32_t { return mem->rd(TEB_ADDR + 0x34); });
    defineApi(K, "SetHandleCount", 1, [](Call& c) -> uint32_t { return c.a(0); });
    defineApi(K, "SetConsoleCtrlHandler", 2, [](Call&) -> uint32_t { return 1; });
    defineApi(K, "GetEnvironmentStrings", 0, [](Call&) -> uint32_t {
        static uint32_t env = 0;
        if (!env) env = alloc(16);
        return env;
    });
    defineApi(K, "GetEnvironmentStringsW", 0, [](Call&) -> uint32_t {
        static uint32_t env = 0;
        if (!env) env = alloc(16);
        return env;
    });
    defineApi(K, "FreeEnvironmentStringsA", 1, [](Call&) -> uint32_t { return 1; });
    defineApi(K, "FreeEnvironmentStringsW", 1, [](Call&) -> uint32_t { return 1; });
    defineApi(K, "SetEnvironmentVariableA", 2, [](Call&) -> uint32_t { return 1; });
    defineApi(K, "OutputDebugStringA", 1, [](Call& c) -> uint32_t {
        log("OutputDebugString: %s", c.s(0).c_str());
        return 0;
    });
    defineApi(K, "DebugBreak", 0, [](Call&) -> uint32_t { log("DebugBreak"); return 0; });
    defineApi(K, "RaiseException", 4, [](Call& c) -> uint32_t {
        char b[96];
        snprintf(b, sizeof b, "RaiseException(%08x)", c.a(0));
        c.c.fault = b;
        return 0;
    });
    defineApi(K, "UnhandledExceptionFilter", 1, [](Call&) -> uint32_t { return 1; });
    defineApi(K, "RtlUnwind", 4, [](Call& c) -> uint32_t {
        // pop SEH frames up to the target frame (no __finally handlers are run)
        if (c.a(0)) mem->wd(TEB_ADDR, c.a(0));
        return 0;
    });
    defineApi(K, "InterlockedIncrement", 1, [](Call& c) -> uint32_t {
        uint32_t v = mem->rd(c.a(0)) + 1;
        mem->wd(c.a(0), v);
        return v;
    });
    defineApi(K, "InterlockedDecrement", 1, [](Call& c) -> uint32_t {
        uint32_t v = mem->rd(c.a(0)) - 1;
        mem->wd(c.a(0), v);
        return v;
    });
    defineApi(K, "IsBadReadPtr", 2, [](Call& c) -> uint32_t { return mem->valid(c.a(0), c.a(1)) && c.a(0) >= 0x1000 ? 0 : 1; });
    defineApi(K, "IsBadWritePtr", 2, [](Call& c) -> uint32_t { return mem->valid(c.a(0), c.a(1)) && c.a(0) >= 0x1000 ? 0 : 1; });

    // ---------------------------------------------------------------- memory
    defineApi(K, "HeapCreate", 3, [](Call&) -> uint32_t { return 0x00050000; });
    defineApi(K, "HeapDestroy", 1, [](Call&) -> uint32_t { return 1; });
    defineApi(K, "HeapAlloc", 3, [](Call& c) -> uint32_t { return alloc(c.a(2) ? c.a(2) : 1, (c.a(1) & 8) != 0); });
    defineApi(K, "HeapSize", 3, [](Call& c) -> uint32_t { uint32_t n = allocSize(c.a(2)); return n ? n : 0xffffffffu; });
    defineApi(K, "HeapFree", 3, [](Call& c) -> uint32_t { free(c.a(2)); return 1; });
    defineApi(K, "HeapValidate", 3, [](Call&) -> uint32_t { return 1; });
    defineApi(K, "HeapReAlloc", 4, [](Call& c) -> uint32_t {
        uint32_t p = c.a(2), size = c.a(3) ? c.a(3) : 1;
        if (c.a(1) & 0x10) return resizeInPlace(p, size) ? p : 0;  // HEAP_REALLOC_IN_PLACE_ONLY
        return realloc(p, size);
    });
    defineApi(K, "VirtualAlloc", 4, [](Call& c) -> uint32_t {
        uint32_t addr = c.a(0), size = c.a(1), type = c.a(2);
        if (!size) { setLastError(87); return 0; }
        if (addr) {
            // commit (or re-reserve) inside an existing reservation
            if (VirtRegion* v = virtFind(addr)) {
                uint32_t first = (addr & ~0xfffu), last = (addr + size - 1) & ~0xfffu;
                if (last >= v->base + v->size) { setLastError(487); return 0; }
                if (type & 0x1000)
                    for (uint32_t p = first; p <= last; p += 0x1000) {
                        uint32_t i = (p - v->base) >> 12;
                        if (!v->committed[i]) { memset(mem->ptr(p), 0, 0x1000); v->committed[i] = true; }
                    }
                return first;
            }
            if (!(type & 0x2000)) { setLastError(487); return 0; }
        }
        uint32_t sz = (size + 0xfff) & ~0xfffu;
        uint32_t raw = alloc(sz + 0x10000, false);
        if (!raw) { setLastError(8); return 0; }
        uint32_t base = (raw + 0xffff) & ~0xffffu;
        VirtRegion& v = g_virt[base];
        v.base = base;
        v.raw = raw;
        v.size = sz;
        v.committed.assign(sz >> 12, (type & 0x1000) != 0);
        memset(mem->ptr(base), 0, sz);
        return base;
    });
    defineApi(K, "VirtualFree", 3, [](Call& c) -> uint32_t {
        uint32_t a = c.a(0), n = c.a(1);
        VirtRegion* v = virtFind(a);
        if (!v) { setLastError(487); return 0; }
        if (c.a(2) & 0x8000) {  // MEM_RELEASE
            if (a != v->base || n) { setLastError(87); return 0; }
            free(v->raw);
            g_virt.erase(v->base);
            return 1;
        }
        // MEM_DECOMMIT (size 0: the whole region)
        uint32_t first = a & ~0xfffu, end = n ? std::min(v->base + v->size, (a + n + 0xfff) & ~0xfffu) : v->base + v->size;
        for (uint32_t p = first; p < end; p += 0x1000) v->committed[(p - v->base) >> 12] = false;
        return 1;
    });
    defineApi(K, "VirtualQuery", 3, [](Call& c) -> uint32_t { return virtQuery(c.a(0), c.a(1), c.a(2)); });
    defineApi(K, "VirtualQueryEx", 4, [](Call& c) -> uint32_t { return virtQuery(c.a(1), c.a(2), c.a(3)); });

    // ---------------------------------------------------------------- strings / code pages
    defineApi(K, "GetACP", 0, [](Call&) -> uint32_t { return 1252; });
    defineApi(K, "GetOEMCP", 0, [](Call&) -> uint32_t { return 437; });
    defineApi(K, "GetCPInfo", 2, [](Call& c) -> uint32_t {
        memset(mem->ptr(c.a(1)), 0, 20);
        mem->wd(c.a(1), 1);       // MaxCharSize
        mem->wb(c.a(1) + 4, '?');  // DefaultChar
        return 1;
    });
    defineApi(K, "MultiByteToWideChar", 6, [](Call& c) -> uint32_t {
        uint32_t src = c.a(2), dst = c.a(4);
        int32_t n = c.i(3), cap = c.i(5);
        if (n < 0) n = (int32_t)mem->str(src).size() + 1;
        if (cap == 0) return (uint32_t)n;
        int32_t m = std::min(n, cap);
        for (int32_t i = 0; i < m; i++) mem->ww(dst + 2 * i, mem->rb(src + i));
        return (uint32_t)m;
    });
    defineApi(K, "WideCharToMultiByte", 8, [](Call& c) -> uint32_t {
        uint32_t src = c.a(2), dst = c.a(4);
        int32_t n = c.i(3), cap = c.i(5);
        if (n < 0) { n = 0; while (mem->rw(src + 2 * n)) n++; n++; }
        if (cap == 0) return (uint32_t)n;
        int32_t m = std::min(n, cap);
        for (int32_t i = 0; i < m; i++) {
            uint16_t w = mem->rw(src + 2 * i);
            mem->wb(dst + i, w < 256 ? (uint8_t)w : '?');
        }
        return (uint32_t)m;
    });
    defineApi(K, "GetStringTypeA", 5, [](Call& c) -> uint32_t {
        int32_t n = c.i(3);
        if (n < 0) n = (int32_t)c.s(2).size() + 1;
        for (int32_t i = 0; i < n; i++) mem->ww(c.a(4) + 2 * i, (uint16_t)ctype1(mem->rb(c.a(2) + i)));
        return 1;
    });
    defineApi(K, "GetStringTypeW", 4, [](Call& c) -> uint32_t {
        int32_t n = c.i(2);
        if (n < 0) { n = 0; while (mem->rw(c.a(1) + 2 * n)) n++; n++; }
        for (int32_t i = 0; i < n; i++) {
            uint16_t w = mem->rw(c.a(1) + 2 * i);
            mem->ww(c.a(3) + 2 * i, (uint16_t)(w < 256 ? ctype1(w) : 0x100));
        }
        return 1;
    });
    defineApi(K, "LCMapStringA", 6, [](Call& c) -> uint32_t {
        uint32_t flags = c.a(1), src = c.a(2), dst = c.a(4);
        int32_t n = c.i(3), cap = c.i(5);
        if (n < 0) n = (int32_t)mem->str(src).size() + 1;
        if (cap == 0) return (uint32_t)n;
        int32_t m = std::min(n, cap);
        for (int32_t i = 0; i < m; i++) {
            unsigned ch = mem->rb(src + i);
            if (flags & 0x100) ch = mapCase(ch, false);
            if (flags & 0x200) ch = mapCase(ch, true);
            mem->wb(dst + i, (uint8_t)ch);
        }
        return (uint32_t)m;
    });
    defineApi(K, "LCMapStringW", 6, [](Call& c) -> uint32_t {
        uint32_t flags = c.a(1), src = c.a(2), dst = c.a(4);
        int32_t n = c.i(3), cap = c.i(5);
        if (n < 0) { n = 0; while (mem->rw(src + 2 * n)) n++; n++; }
        if (cap == 0) return (uint32_t)n;
        int32_t m = std::min(n, cap);
        for (int32_t i = 0; i < m; i++) {
            unsigned ch = mem->rw(src + 2 * i);
            if (ch < 256) {
                if (flags & 0x100) ch = mapCase(ch, false);
                if (flags & 0x200) ch = mapCase(ch, true);
            }
            mem->ww(dst + 2 * i, (uint16_t)ch);
        }
        return (uint32_t)m;
    });
    auto cmp = [](uint32_t flags, const std::vector<unsigned>& a, const std::vector<unsigned>& b) -> uint32_t {
        size_t n = std::min(a.size(), b.size());
        for (size_t i = 0; i < n; i++) {
            unsigned x = a[i], y = b[i];
            if (flags & 1) { x = mapCase(x, false); y = mapCase(y, false); }
            if (x != y) return x < y ? 1 : 3;
        }
        return a.size() == b.size() ? 2 : (a.size() < b.size() ? 1 : 3);
    };
    defineApi(K, "CompareStringA", 6, [cmp](Call& c) -> uint32_t {
        auto get = [&](uint32_t p, int32_t n) {
            std::vector<unsigned> v;
            if (n < 0) { std::string s = mem->str(p); for (unsigned char ch : s) v.push_back(ch); }
            else for (int32_t i = 0; i < n; i++) v.push_back(mem->rb(p + i));
            return v;
        };
        return cmp(c.a(1), get(c.a(2), c.i(3)), get(c.a(4), c.i(5)));
    });
    defineApi(K, "CompareStringW", 6, [cmp](Call& c) -> uint32_t {
        auto get = [&](uint32_t p, int32_t n) {
            std::vector<unsigned> v;
            if (n < 0) { for (uint32_t i = 0; mem->rw(p + 2 * i); i++) v.push_back(mem->rw(p + 2 * i)); }
            else for (int32_t i = 0; i < n; i++) v.push_back(mem->rw(p + 2 * i));
            return v;
        };
        return cmp(c.a(1), get(c.a(2), c.i(3)), get(c.a(4), c.i(5)));
    });

    // ---------------------------------------------------------------- files
    defineApi(K, "GetStdHandle", 1, [](Call& c) -> uint32_t {
        int32_t n = c.i(0);
        if (n == -10) return g_stdHandles[0];
        if (n == -11) return g_stdHandles[1];
        if (n == -12) return g_stdHandles[2];
        return 0xffffffffu;
    });
    defineApi(K, "SetStdHandle", 2, [](Call&) -> uint32_t { return 1; });
    defineApi(K, "GetFileType", 1, [](Call& c) -> uint32_t {
        auto f = handleAs<FileObj>(c.a(0));
        if (!f) return 0;
        return f->stdNo >= 0 ? 2 : 1;
    });
    defineApi(K, "CreateFileA", 7, [](Call& c) -> uint32_t {
        std::string name = c.s(0);
        uint32_t access = c.a(1), disp = c.a(4);
        bool exists = dos::g_vfs.exists(name) && !dos::g_vfs.isDir(name);
        bool write = access & 0x40000000u;
        if ((disp == 3 || disp == 5) && !exists) {
            log("CreateFileA(%s): not found", name.c_str());
            setLastError(2);
            return 0xffffffffu;
        }
        if (disp == 1 && exists) { setLastError(80); return 0xffffffffu; }
        bool create = disp == 1 || disp == 2 || disp == 4;
        bool trunc = disp == 2 || disp == 5;
        int vh = dos::g_vfs.open(name, write ? 2 : 0, create, trunc);
        if (vh < 0) {
            log("CreateFileA(%s) failed", name.c_str());
            setLastError(exists ? 5 : 3);
            return 0xffffffffu;
        }
        auto f = std::make_shared<FileObj>();
        f->vh = vh;
        log("CreateFileA(%s%s)", dos::g_vfs.absolute(name).c_str(), write ? ", write" : "");
        setLastError((disp == 2 || disp == 4) && exists ? 183 : 0);
        return addHandle(f, HType::File);
    });
    defineApi(K, "CloseHandle", 1, [](Call& c) -> uint32_t {
        auto f = handleAs<FileObj>(c.a(0));
        if (f && f->vh >= 0) dos::g_vfs.close(f->vh);
        if (f && f->stdNo >= 0) return 1;
        closeHandle(c.a(0));
        return 1;
    });
    defineApi(K, "ReadFile", 5, [](Call& c) -> uint32_t {
        auto f = handleAs<FileObj>(c.a(0));
        uint32_t n = 0;
        if (f && f->vh >= 0) {
            auto* vf = dos::g_vfs.get(f->vh);
            if (vf && mem->valid(c.a(1), c.a(2))) n = (uint32_t)fread(mem->ptr(c.a(1)), 1, c.a(2), vf->f);
        }
        if (c.a(3)) mem->wd(c.a(3), n);
        return f ? 1 : 0;
    });
    defineApi(K, "WriteFile", 5, [](Call& c) -> uint32_t {
        auto f = handleAs<FileObj>(c.a(0));
        uint32_t n = 0;
        if (f && f->vh >= 0) {
            auto* vf = dos::g_vfs.get(f->vh);
            if (vf && mem->valid(c.a(1), c.a(2))) n = (uint32_t)fwrite(mem->ptr(c.a(1)), 1, c.a(2), vf->f);
        } else if (f) {
            std::string s((const char*)mem->ptr(c.a(1)), c.a(2));
            log("stdio: %s", s.c_str());
            n = c.a(2);
        }
        if (c.a(3)) mem->wd(c.a(3), n);
        return f ? 1 : 0;
    });
    defineApi(K, "SetFilePointer", 4, [](Call& c) -> uint32_t {
        auto f = handleAs<FileObj>(c.a(0));
        if (!f || f->vh < 0) return 0xffffffffu;
        auto* vf = dos::g_vfs.get(f->vh);
        if (!vf) return 0xffffffffu;
        int whence = c.a(3) == 0 ? SEEK_SET : c.a(3) == 1 ? SEEK_CUR : SEEK_END;
        fseek(vf->f, (long)c.i(1), whence);
        if (c.a(2)) mem->wd(c.a(2), 0);
        return (uint32_t)ftell(vf->f);
    });
    defineApi(K, "GetFileSize", 2, [](Call& c) -> uint32_t {
        auto f = handleAs<FileObj>(c.a(0));
        if (!f || f->vh < 0) return 0xffffffffu;
        auto* vf = dos::g_vfs.get(f->vh);
        long cur = ftell(vf->f);
        fseek(vf->f, 0, SEEK_END);
        long size = ftell(vf->f);
        fseek(vf->f, cur, SEEK_SET);
        if (c.a(1)) mem->wd(c.a(1), 0);
        return (uint32_t)size;
    });
    defineApi(K, "SetEndOfFile", 1, [](Call& c) -> uint32_t {
        auto f = handleAs<FileObj>(c.a(0));
        if (!f || f->vh < 0) return 0;
        auto* vf = dos::g_vfs.get(f->vh);
        fflush(vf->f);
        long pos = ftell(vf->f);
        std::error_code ec;
        fs::resize_file(dos::g_vfs.toHost(vf->dosPath), (uintmax_t)pos, ec);
        return ec ? 0 : 1;
    });
    defineApi(K, "FlushFileBuffers", 1, [](Call& c) -> uint32_t {
        auto f = handleAs<FileObj>(c.a(0));
        if (f && f->vh >= 0) if (auto* vf = dos::g_vfs.get(f->vh)) fflush(vf->f);
        return 1;
    });
    defineApi(K, "DeleteFileA", 1, [](Call& c) -> uint32_t {
        std::string h = dos::g_vfs.toHost(c.s(0));
        std::error_code ec;
        if (h.empty() || !fs::remove(h, ec)) { setLastError(2); return 0; }
        return 1;
    });
    defineApi(K, "GetFileAttributesA", 1, [](Call& c) -> uint32_t {
        std::string n = c.s(0);
        if (!dos::g_vfs.exists(n)) { setLastError(2); return 0xffffffffu; }
        return dos::g_vfs.isDir(n) ? 0x10 : 0x20;
    });
    registerKernel32Ext();
}

}  // namespace emu

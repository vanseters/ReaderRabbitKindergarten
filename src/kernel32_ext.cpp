// More of KERNEL32: version, threads and synchronisation (single-threaded stand-ins), time, global/local
// memory, lstr*, directories, drives, profile (INI) files and serial-port stubs.
#include <chrono>
#include <cstring>
#include <ctime>
#include <filesystem>

#include "emu.h"
#include "host.h"
#include "vfs.h"

namespace fs = std::filesystem;

namespace emu {

char g_cdDrive = 'D';  // drive letter of the game CD (set by main)

struct FindObj2 : Object {
    std::string dir;
    std::vector<std::string> names;
    size_t next = 0;
};

static bool wildMatch2(const char* p, const char* s) {
    if (!*p) return !*s;
    if (*p == '*') return wildMatch2(p + 1, s) || (*s && wildMatch2(p, s + 1));
    if (*p == '?' && !*s) return wildMatch2(p + 1, s);  // DOS: '?' matches nothing at the end
    if (!*s) return false;
    if (*p == '?' || toupper((unsigned char)*p) == toupper((unsigned char)*s)) return wildMatch2(p + 1, s + 1);
    return false;
}

static bool dosMatch(const std::string& mask, const std::string& name) {
    if (mask == "*.*" || mask == "*") return true;
    if (wildMatch2(mask.c_str(), name.c_str())) return true;
    // "NAME.*" also matches "NAME" without an extension
    if (name.find('.') == std::string::npos) return wildMatch2(mask.c_str(), (name + ".").c_str());
    return false;
}

// FILETIME (100 ns since 1601) <-> Unix time
static uint64_t unixToFileTime(int64_t t) { return (uint64_t)(t + 11644473600LL) * 10000000ULL; }
static int64_t fileTimeToUnix(uint64_t ft) { return (int64_t)(ft / 10000000ULL) - 11644473600LL; }

static void writeSystemTime(uint32_t p, const std::tm& tm, int ms) {
    mem->ww(p, (uint16_t)(tm.tm_year + 1900));
    mem->ww(p + 2, (uint16_t)(tm.tm_mon + 1));
    mem->ww(p + 4, (uint16_t)tm.tm_wday);
    mem->ww(p + 6, (uint16_t)tm.tm_mday);
    mem->ww(p + 8, (uint16_t)tm.tm_hour);
    mem->ww(p + 10, (uint16_t)tm.tm_min);
    mem->ww(p + 12, (uint16_t)tm.tm_sec);
    mem->ww(p + 14, (uint16_t)ms);
}

static std::tm gmtimeSafe(time_t t) {
    std::tm r{};
#ifdef _WIN32
    gmtime_s(&r, &t);
#else
    gmtime_r(&t, &r);
#endif
    return r;
}
static std::tm localtimeSafe(time_t t) {
    std::tm r{};
#ifdef _WIN32
    localtime_s(&r, &t);
#else
    localtime_r(&t, &r);
#endif
    return r;
}

static void fillFindData2(uint32_t fd, const std::string& hostPath, const std::string& name) {
    std::error_code ec;
    bool dir = fs::is_directory(hostPath, ec);
    uint64_t size = dir ? 0 : fs::file_size(hostPath, ec);
    memset(mem->ptr(fd), 0, 320);
    mem->wd(fd, dir ? 0x10 : 0x20);
    uint64_t ft = unixToFileTime(896443538);  // 1998-05-29
    auto t = fs::last_write_time(hostPath, ec);
    if (!ec) {
        auto sys = std::chrono::time_point_cast<std::chrono::seconds>(t - decltype(t)::clock::now() + std::chrono::system_clock::now());
        ft = unixToFileTime(sys.time_since_epoch().count());
    }
    for (int k = 0; k < 3; k++) { mem->wd(fd + 4 + 8 * k, (uint32_t)ft); mem->wd(fd + 8 + 8 * k, (uint32_t)(ft >> 32)); }
    mem->wd(fd + 28, (uint32_t)(size >> 32));
    mem->wd(fd + 32, (uint32_t)size);
    mem->wstr(fd + 44, name.substr(0, 259));
    std::string alt = dos::upper(name);
    if (alt.size() <= 12) mem->wstr(fd + 304, alt);
}

static uint32_t profileGet(const std::string& file, uint32_t secP, uint32_t keyP, uint32_t defP, uint32_t buf, uint32_t size) {
    std::string host = dos::g_vfs.toHost(file);
    std::string def = defP ? mem->str(defP) : "";
    std::string out;
    if (!secP || !keyP) {
        // enumerate sections or keys: names separated by NULs, double NUL at the end
        std::vector<std::string> names = secP ? dos::iniKeys(host, mem->str(secP)) : std::vector<std::string>();
        for (auto& n : names) { out += n; out.push_back('\0'); }
        uint32_t n = std::min<uint32_t>((uint32_t)out.size(), size > 1 ? size - 1 : 0);
        if (size) { memcpy(mem->ptr(buf), out.data(), n); mem->wb(buf + n, 0); if (n + 1 < size) mem->wb(buf + n + 1, 0); }
        return n;
    }
    bool found = false;
    std::string v = dos::iniGet(host, mem->str(secP), mem->str(keyP), found);
    if (!found) v = def;
    if (!size) return 0;
    std::string t = v.substr(0, size - 1);
    mem->wstr(buf, t);
    return (uint32_t)t.size();
}

void registerKernel32Ext() {
    const std::string K = "KERNEL32.dll";
    // ---------------------------------------------------------------- version / process
    defineApi(K, "GetVersionExA", 1, [](Call& c) -> uint32_t {
        uint32_t p = c.a(0);
        uint32_t size = mem->rd(p);
        memset(mem->ptr(p + 4), 0, std::min<uint32_t>(size, 148) - 4);
        mem->wd(p + 4, 4);
        mem->wd(p + 8, 0);
        mem->wd(p + 12, 0x040003b6);  // 4.0.950
        mem->wd(p + 16, 1);           // VER_PLATFORM_WIN32_WINDOWS
        return 1;
    });
    defineApi(K, "GetCurrentThreadId", 0, [](Call&) -> uint32_t { return 2; });
    defineApi(K, "GetCurrentThread", 0, [](Call&) -> uint32_t { return 0xfffffffeu; });
    defineApi(K, "SetErrorMode", 1, [](Call&) -> uint32_t { return 0; });
    defineApi(K, "SetLastError", 1, [](Call& c) -> uint32_t { setLastError(c.a(0)); return 0; });
    defineApi(K, "GetWindowsDirectoryA", 2, [](Call& c) -> uint32_t {
        std::string s = "C:\\WINDOWS";
        if (c.a(1) <= s.size()) return (uint32_t)s.size() + 1;
        mem->wstr(c.a(0), s);
        return (uint32_t)s.size();
    });
    defineApi(K, "GetEnvironmentVariableA", 3, [](Call&) -> uint32_t { setLastError(203); return 0; });
    defineApi(K, "FatalAppExitA", 2, [](Call& c) -> uint32_t {
        c.c.fault = "FatalAppExit: " + c.s(1);
        return 0;
    });
    defineApi(K, "GetSystemInfo", 1, [](Call& c) -> uint32_t {
        uint32_t p = c.a(0);
        memset(mem->ptr(p), 0, 36);
        mem->wd(p + 4, 4096);
        mem->wd(p + 8, 0x10000);
        mem->wd(p + 12, 0x7fff0000);
        mem->wd(p + 16, 1);
        mem->wd(p + 20, 1);
        mem->wd(p + 24, 586);
        mem->wd(p + 28, 0x10000);
        mem->ww(p + 32, 5);
        return 0;
    });
    defineApi(K, "GlobalMemoryStatus", 1, [](Call& c) -> uint32_t {
        uint32_t p = c.a(0);
        mem->wd(p, 32);
        mem->wd(p + 4, 30);
        mem->wd(p + 8, 64u << 20);
        mem->wd(p + 12, 48u << 20);
        mem->wd(p + 16, 128u << 20);
        mem->wd(p + 20, 96u << 20);
        mem->wd(p + 24, 0x7ffe0000u);
        mem->wd(p + 28, 0x7f000000u);
        return 0;
    });

    // ---------------------------------------------------------------- threads and synchronisation (one thread)
    struct Tls { std::map<uint32_t, uint32_t> v; uint32_t next = 1; };
    static Tls tls;
    defineApi(K, "TlsAlloc", 0, [](Call&) -> uint32_t { uint32_t i = tls.next++; tls.v[i] = 0; return i; });
    defineApi(K, "TlsFree", 1, [](Call& c) -> uint32_t { tls.v.erase(c.a(0)); return 1; });
    defineApi(K, "TlsGetValue", 1, [](Call& c) -> uint32_t { setLastError(0); return tls.v[c.a(0)]; });
    defineApi(K, "TlsSetValue", 2, [](Call& c) -> uint32_t { tls.v[c.a(0)] = c.a(1); return 1; });
    defineApi(K, "InitializeCriticalSection", 1, [](Call& c) -> uint32_t { memset(mem->ptr(c.a(0)), 0, 24); return 0; });
    defineApi(K, "DeleteCriticalSection", 1, [](Call&) -> uint32_t { return 0; });
    defineApi(K, "EnterCriticalSection", 1, [](Call&) -> uint32_t { return 0; });
    defineApi(K, "LeaveCriticalSection", 1, [](Call&) -> uint32_t { return 0; });
    defineApi(K, "CreateEventA", 4, [](Call&) -> uint32_t { return addHandle(std::make_shared<Object>(), HType::Event); });
    defineApi(K, "CreateMutexA", 3, [](Call&) -> uint32_t { return addHandle(std::make_shared<Object>(), HType::Event); });
    defineApi(K, "ReleaseMutex", 1, [](Call&) -> uint32_t { return 1; });
    defineApi(K, "SetEvent", 1, [](Call&) -> uint32_t { return 1; });
    defineApi(K, "ResetEvent", 1, [](Call&) -> uint32_t { return 1; });
    defineApi(K, "WaitForSingleObject", 2, [](Call&) -> uint32_t { return 0; });
    defineApi(K, "Sleep", 1, [](Call& c) -> uint32_t {
        uint64_t until = nowMs() + c.a(0);
        do {
            onIdle();
            pollAudio();
            if (host::isHeadless()) break;
            uint64_t n = nowMs();
            if (n >= until) break;
            host::wait((int)std::min<uint64_t>(until - n, 10));
        } while (true);
        return 0;
    });

    // ---------------------------------------------------------------- time
    defineApi(K, "GetTickCount", 0, [](Call&) -> uint32_t { return (uint32_t)nowMs(); });
    defineApi(K, "GetLocalTime", 1, [](Call& c) -> uint32_t {
        auto now = std::chrono::system_clock::now();
        time_t t = std::chrono::system_clock::to_time_t(now);
        int ms = (int)(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000);
        writeSystemTime(c.a(0), localtimeSafe(t), ms);
        return 0;
    });
    defineApi(K, "GetSystemTime", 1, [](Call& c) -> uint32_t {
        auto now = std::chrono::system_clock::now();
        time_t t = std::chrono::system_clock::to_time_t(now);
        int ms = (int)(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000);
        writeSystemTime(c.a(0), gmtimeSafe(t), ms);
        return 0;
    });
    defineApi(K, "GetTimeZoneInformation", 1, [](Call& c) -> uint32_t {
        memset(mem->ptr(c.a(0)), 0, 172);
        return 0;  // TIME_ZONE_ID_UNKNOWN, bias 0: local time = UTC for the C runtime
    });
    defineApi(K, "FileTimeToSystemTime", 2, [](Call& c) -> uint32_t {
        uint64_t ft = mem->rd(c.a(0)) | ((uint64_t)mem->rd(c.a(0) + 4) << 32);
        writeSystemTime(c.a(1), gmtimeSafe((time_t)fileTimeToUnix(ft)), (int)((ft / 10000) % 1000));
        return 1;
    });
    defineApi(K, "FileTimeToLocalFileTime", 2, [](Call& c) -> uint32_t {
        mem->wd(c.a(1), mem->rd(c.a(0)));
        mem->wd(c.a(1) + 4, mem->rd(c.a(0) + 4));
        return 1;
    });
    defineApi(K, "LocalFileTimeToFileTime", 2, [](Call& c) -> uint32_t {
        mem->wd(c.a(1), mem->rd(c.a(0)));
        mem->wd(c.a(1) + 4, mem->rd(c.a(0) + 4));
        return 1;
    });
    defineApi(K, "SystemTimeToFileTime", 2, [](Call& c) -> uint32_t {
        uint32_t p = c.a(0);
        std::tm tm{};
        tm.tm_year = mem->rw(p) - 1900;
        tm.tm_mon = mem->rw(p + 2) - 1;
        tm.tm_mday = mem->rw(p + 6);
        tm.tm_hour = mem->rw(p + 8);
        tm.tm_min = mem->rw(p + 10);
        tm.tm_sec = mem->rw(p + 12);
#ifdef _WIN32
        time_t t = _mkgmtime(&tm);
#else
        time_t t = timegm(&tm);
#endif
        uint64_t ft = unixToFileTime(t) + (uint64_t)mem->rw(p + 14) * 10000;
        mem->wd(c.a(1), (uint32_t)ft);
        mem->wd(c.a(1) + 4, (uint32_t)(ft >> 32));
        return 1;
    });
    defineApi(K, "DosDateTimeToFileTime", 3, [](Call& c) -> uint32_t {
        uint32_t d = c.a(0), t = c.a(1);
        std::tm tm{};
        tm.tm_year = (int)((d >> 9) & 0x7f) + 80;
        tm.tm_mon = (int)((d >> 5) & 15) - 1;
        tm.tm_mday = (int)(d & 31);
        tm.tm_hour = (int)((t >> 11) & 31);
        tm.tm_min = (int)((t >> 5) & 63);
        tm.tm_sec = (int)(t & 31) * 2;
#ifdef _WIN32
        time_t tt = _mkgmtime(&tm);
#else
        time_t tt = timegm(&tm);
#endif
        uint64_t ft = unixToFileTime(tt);
        mem->wd(c.a(2), (uint32_t)ft);
        mem->wd(c.a(2) + 4, (uint32_t)(ft >> 32));
        return 1;
    });
    defineApi(K, "FileTimeToDosDateTime", 3, [](Call& c) -> uint32_t {
        uint64_t ft = mem->rd(c.a(0)) | ((uint64_t)mem->rd(c.a(0) + 4) << 32);
        std::tm tm = gmtimeSafe((time_t)fileTimeToUnix(ft));
        mem->ww(c.a(1), (uint16_t)(((tm.tm_year - 80) << 9) | ((tm.tm_mon + 1) << 5) | tm.tm_mday));
        mem->ww(c.a(2), (uint16_t)((tm.tm_hour << 11) | (tm.tm_min << 5) | (tm.tm_sec / 2)));
        return 1;
    });
    defineApi(K, "CompareFileTime", 2, [](Call& c) -> uint32_t {
        uint64_t a = mem->rd(c.a(0)) | ((uint64_t)mem->rd(c.a(0) + 4) << 32);
        uint64_t b = mem->rd(c.a(1)) | ((uint64_t)mem->rd(c.a(1) + 4) << 32);
        return a < b ? 0xffffffffu : a > b ? 1 : 0;
    });
    defineApi(K, "SetFileTime", 4, [](Call&) -> uint32_t { return 1; });
    defineApi(K, "GetFileTime", 4, [](Call& c) -> uint32_t {
        uint64_t ft = unixToFileTime(time(nullptr));
        for (int i = 1; i <= 3; i++) if (c.a(i)) { mem->wd(c.a(i), (uint32_t)ft); mem->wd(c.a(i) + 4, (uint32_t)(ft >> 32)); }
        return 1;
    });

    // ---------------------------------------------------------------- global / local memory (handles are pointers)
    auto galloc = [](Call& c) -> uint32_t { return alloc(c.a(1) ? c.a(1) : 1, true); };
    defineApi(K, "GlobalAlloc", 2, galloc);
    defineApi(K, "LocalAlloc", 2, galloc);
    defineApi(K, "GlobalLock", 1, [](Call& c) -> uint32_t { return c.a(0); });
    defineApi(K, "LocalLock", 1, [](Call& c) -> uint32_t { return c.a(0); });
    defineApi(K, "GlobalUnlock", 1, [](Call&) -> uint32_t { return 1; });
    defineApi(K, "LocalUnlock", 1, [](Call&) -> uint32_t { return 1; });
    defineApi(K, "GlobalHandle", 1, [](Call& c) -> uint32_t { return c.a(0); });
    defineApi(K, "LocalHandle", 1, [](Call& c) -> uint32_t { return c.a(0); });
    defineApi(K, "GlobalSize", 1, [](Call& c) -> uint32_t { return allocSize(c.a(0)); });
    defineApi(K, "LocalSize", 1, [](Call& c) -> uint32_t { return allocSize(c.a(0)); });
    defineApi(K, "GlobalFlags", 1, [](Call&) -> uint32_t { return 0; });
    defineApi(K, "GlobalFree", 1, [](Call& c) -> uint32_t { free(c.a(0)); return 0; });
    defineApi(K, "LocalFree", 1, [](Call& c) -> uint32_t { free(c.a(0)); return 0; });
    auto grealloc = [](Call& c) -> uint32_t {
        uint32_t p = c.a(0), size = c.a(1) ? c.a(1) : 1;
        if (c.a(2) & 0x80) return p;  // GMEM_MODIFY
        uint32_t old = allocSize(p);
        uint32_t n = realloc(p, size);
        if (n && (c.a(2) & 0x40) && size > old) memset(mem->ptr(n + old), 0, size - old);  // GMEM_ZEROINIT
        return n;
    };
    defineApi(K, "GlobalReAlloc", 3, grealloc);
    defineApi(K, "LocalReAlloc", 3, grealloc);
    defineApi(K, "GlobalCompact", 1, [](Call&) -> uint32_t { return 16u << 20; });

    // ---------------------------------------------------------------- lstr*
    defineApi(K, "lstrlenA", 1, [](Call& c) -> uint32_t { return c.a(0) ? (uint32_t)mem->str(c.a(0), 1 << 20).size() : 0; });
    defineApi(K, "lstrcpyA", 2, [](Call& c) -> uint32_t { mem->wstr(c.a(0), mem->str(c.a(1), 1 << 20)); return c.a(0); });
    defineApi(K, "lstrcpynA", 3, [](Call& c) -> uint32_t {
        int n = c.i(2);
        if (n <= 0) return c.a(0);
        mem->wstr(c.a(0), mem->str(c.a(1), 1 << 20).substr(0, (size_t)n - 1));
        return c.a(0);
    });
    defineApi(K, "lstrcatA", 2, [](Call& c) -> uint32_t {
        std::string a = mem->str(c.a(0), 1 << 20);
        mem->wstr(c.a(0) + (uint32_t)a.size(), mem->str(c.a(1), 1 << 20));
        return c.a(0);
    });
    defineApi(K, "lstrcmpA", 2, [](Call& c) -> uint32_t {
        int r = strcmp(mem->str(c.a(0)).c_str(), mem->str(c.a(1)).c_str());
        return (uint32_t)(r < 0 ? -1 : r > 0 ? 1 : 0);
    });
    defineApi(K, "lstrcmpiA", 2, [](Call& c) -> uint32_t {
        std::string a = dos::upper(mem->str(c.a(0))), b = dos::upper(mem->str(c.a(1)));
        int r = strcmp(a.c_str(), b.c_str());
        return (uint32_t)(r < 0 ? -1 : r > 0 ? 1 : 0);
    });
    defineApi(K, "MulDiv", 3, [](Call& c) -> uint32_t {
        if (!c.i(2)) return 0xffffffffu;
        int64_t r = (int64_t)c.i(0) * c.i(1);
        int64_t z = c.i(2);
        r = (r >= 0) == (z > 0) ? (r + z / 2) / z : (r - z / 2) / z;
        return (uint32_t)(int32_t)r;
    });
    defineApi(K, "IsBadCodePtr", 1, [](Call& c) -> uint32_t { return mem->valid(c.a(0), 1) && c.a(0) >= 0x1000 ? 0 : 1; });
    defineApi(K, "IsBadStringPtrA", 2, [](Call& c) -> uint32_t { return mem->valid(c.a(0), 1) && c.a(0) >= 0x1000 ? 0 : 1; });

    // ---------------------------------------------------------------- directories and files
    defineApi(K, "GetCurrentDirectoryA", 2, [](Call& c) -> uint32_t {
        std::string s = dos::g_vfs.cwd();
        if (c.a(0) <= s.size()) return (uint32_t)s.size() + 1;
        mem->wstr(c.a(1), s);
        return (uint32_t)s.size();
    });
    defineApi(K, "SetCurrentDirectoryA", 1, [](Call& c) -> uint32_t {
        std::string a = dos::g_vfs.absolute(c.s(0));
        if (!dos::g_vfs.isDir(a)) { setLastError(3); return 0; }
        dos::g_vfs.curDrive = a[0];
        dos::g_vfs.curDir[a[0]] = a.size() > 3 ? a.substr(2) : "";
        return 1;
    });
    defineApi(K, "GetFullPathNameA", 4, [](Call& c) -> uint32_t {
        std::string a = dos::g_vfs.absolute(c.s(0));
        if (c.a(1) <= a.size()) return (uint32_t)a.size() + 1;
        mem->wstr(c.a(2), a);
        if (c.a(3)) {
            size_t sl = a.find_last_of('\\');
            mem->wd(c.a(3), c.a(2) + (uint32_t)(sl == std::string::npos ? 0 : sl + 1));
        }
        return (uint32_t)a.size();
    });
    defineApi(K, "GetShortPathNameA", 3, [](Call& c) -> uint32_t {
        std::string a = c.s(0);
        if (c.a(2) <= a.size()) return (uint32_t)a.size() + 1;
        mem->wstr(c.a(1), a);
        return (uint32_t)a.size();
    });
    defineApi(K, "GetTempPathA", 2, [](Call& c) -> uint32_t {
        std::string s = "C:\\WINDOWS\\TEMP\\";
        std::error_code ec;
        fs::create_directories(dos::g_vfs.toHost("C:\\WINDOWS\\TEMP", true), ec);
        if (c.a(0) <= s.size()) return (uint32_t)s.size() + 1;
        mem->wstr(c.a(1), s);
        return (uint32_t)s.size();
    });
    defineApi(K, "CreateDirectoryA", 2, [](Call& c) -> uint32_t {
        std::string name = c.s(0);
        if (dos::g_vfs.exists(name)) { setLastError(183); return 0; }
        std::error_code ec;
        std::string h = dos::g_vfs.toHost(name, true);
        if (h.empty() || !fs::create_directory(h, ec)) { setLastError(3); return 0; }
        return 1;
    });
    defineApi(K, "RemoveDirectoryA", 1, [](Call& c) -> uint32_t {
        std::error_code ec;
        std::string h = dos::g_vfs.toHost(c.s(0));
        return !h.empty() && fs::remove(h, ec) ? 1 : 0;
    });
    defineApi(K, "MoveFileA", 2, [](Call& c) -> uint32_t {
        std::string a = dos::g_vfs.toHost(c.s(0)), b = dos::g_vfs.toHost(c.s(1), true);
        std::error_code ec;
        if (a.empty() || b.empty() || dos::g_vfs.exists(c.s(1))) { setLastError(183); return 0; }
        fs::rename(a, b, ec);
        return ec ? 0 : 1;
    });
    defineApi(K, "CopyFileA", 3, [](Call& c) -> uint32_t {
        std::string a = dos::g_vfs.toHost(c.s(0)), b = dos::g_vfs.toHost(c.s(1), true);
        std::error_code ec;
        if (a.empty() || b.empty()) return 0;
        if (c.a(2) && dos::g_vfs.exists(c.s(1))) { setLastError(80); return 0; }
        fs::copy_file(a, b, fs::copy_options::overwrite_existing, ec);
        return ec ? 0 : 1;
    });
    defineApi(K, "SetFileAttributesA", 2, [](Call& c) -> uint32_t { return dos::g_vfs.exists(c.s(0)) ? 1 : 0; });
    defineApi(K, "FindFirstFileA", 2, [](Call& c) -> uint32_t {
        std::string pat = dos::g_vfs.absolute(c.s(0));
        size_t sl = pat.find_last_of('\\');
        auto f = std::make_shared<FindObj2>();
        f->dir = pat.substr(0, sl == 2 ? 3 : sl);
        std::string mask = pat.substr(sl + 1);
        for (auto& n : dos::g_vfs.list(f->dir)) if (dosMatch(mask, n)) f->names.push_back(n);
        if (f->names.empty()) { setLastError(2); return 0xffffffffu; }
        std::string d = f->dir.size() == 3 ? f->dir.substr(0, 2) : f->dir;
        fillFindData2(c.a(1), dos::g_vfs.toHost(d + "\\" + f->names[0]), f->names[0]);
        f->next = 1;
        return addHandle(f, HType::Find);
    });
    defineApi(K, "FindNextFileA", 2, [](Call& c) -> uint32_t {
        auto f = handleAs<FindObj2>(c.a(0));
        if (!f || f->next >= f->names.size()) { setLastError(18); return 0; }
        std::string d = f->dir.size() == 3 ? f->dir.substr(0, 2) : f->dir;
        fillFindData2(c.a(1), dos::g_vfs.toHost(d + "\\" + f->names[f->next]), f->names[f->next]);
        f->next++;
        return 1;
    });
    defineApi(K, "FindClose", 1, [](Call& c) -> uint32_t { closeHandle(c.a(0)); return 1; });

    // ---------------------------------------------------------------- drives
    defineApi(K, "GetDriveTypeA", 1, [](Call& c) -> uint32_t {
        std::string r = c.a(0) ? c.s(0) : dos::g_vfs.cwd();
        char d = r.empty() ? dos::g_vfs.curDrive : (char)toupper((unsigned char)r[0]);
        if (!dos::g_vfs.drives.count(d)) return 1;  // DRIVE_NO_ROOT_DIR
        return d == g_cdDrive ? 5 : 3;              // DRIVE_CDROM / DRIVE_FIXED
    });
    defineApi(K, "GetLogicalDrives", 0, [](Call&) -> uint32_t {
        uint32_t m = 0;
        for (auto& kv : dos::g_vfs.drives) m |= 1u << (kv.first - 'A');
        return m;
    });
    defineApi(K, "GetLogicalDriveStringsA", 2, [](Call& c) -> uint32_t {
        std::string s;
        for (auto& kv : dos::g_vfs.drives) { s.push_back(kv.first); s += ":\\"; s.push_back('\0'); }
        s.push_back('\0');
        if (c.a(0) < s.size()) return (uint32_t)s.size();
        memcpy(mem->ptr(c.a(1)), s.data(), s.size());
        return (uint32_t)s.size() - 1;
    });
    defineApi(K, "GetVolumeInformationA", 8, [](Call& c) -> uint32_t {
        std::string r = c.s(0);
        char d = r.empty() ? dos::g_vfs.curDrive : (char)toupper((unsigned char)r[0]);
        if (!dos::g_vfs.drives.count(d)) return 0;
        std::string label = d == g_cdDrive ? "RRK20" : "SYSTEM";
        if (c.a(1) && c.a(2)) mem->wstr(c.a(1), label.substr(0, c.a(2) - 1));
        if (c.a(3)) mem->wd(c.a(3), d == g_cdDrive ? 0x0de90515u : 0x1998u);
        if (c.a(4)) mem->wd(c.a(4), 255);
        if (c.a(5)) mem->wd(c.a(5), 0);
        if (c.a(6) && c.a(7)) mem->wstr(c.a(6), std::string(d == g_cdDrive ? "CDFS" : "FAT").substr(0, c.a(7) - 1));
        return 1;
    });
    defineApi(K, "GetDiskFreeSpaceA", 5, [](Call& c) -> uint32_t {
        if (c.a(1)) mem->wd(c.a(1), 64);
        if (c.a(2)) mem->wd(c.a(2), 512);
        if (c.a(3)) mem->wd(c.a(3), 30000);
        if (c.a(4)) mem->wd(c.a(4), 60000);
        return 1;
    });

    // ---------------------------------------------------------------- profile (INI) files
    defineApi(K, "GetPrivateProfileStringA", 6, [](Call& c) -> uint32_t {
        std::string f = c.s(5);
        if (f.find('\\') == std::string::npos && f.find(':') == std::string::npos) f = "C:\\WINDOWS\\" + f;
        return profileGet(f, c.a(0), c.a(1), c.a(2), c.a(3), c.a(4));
    });
    defineApi(K, "GetProfileStringA", 5, [](Call& c) -> uint32_t { return profileGet("C:\\WINDOWS\\WIN.INI", c.a(0), c.a(1), c.a(2), c.a(3), c.a(4)); });
    defineApi(K, "GetPrivateProfileIntA", 4, [](Call& c) -> uint32_t {
        std::string f = c.s(3);
        if (f.find('\\') == std::string::npos && f.find(':') == std::string::npos) f = "C:\\WINDOWS\\" + f;
        bool found = false;
        std::string v = dos::iniGet(dos::g_vfs.toHost(f), c.s(0), c.s(1), found);
        return found ? (uint32_t)atoi(v.c_str()) : c.a(2);
    });
    defineApi(K, "GetProfileIntA", 3, [](Call& c) -> uint32_t {
        bool found = false;
        std::string v = dos::iniGet(dos::g_vfs.toHost("C:\\WINDOWS\\WIN.INI"), c.s(0), c.s(1), found);
        return found ? (uint32_t)atoi(v.c_str()) : c.a(2);
    });
    defineApi(K, "WritePrivateProfileStringA", 4, [](Call& c) -> uint32_t {
        std::string f = c.s(3);
        if (f.find('\\') == std::string::npos && f.find(':') == std::string::npos) f = "C:\\WINDOWS\\" + f;
        std::string v = c.s(2);
        dos::iniSet(dos::g_vfs.toHost(f, true), c.s(0), c.s(1), c.a(2) ? v.c_str() : nullptr);
        return 1;
    });
    defineApi(K, "WriteProfileStringA", 3, [](Call& c) -> uint32_t {
        std::string v = c.s(2);
        dos::iniSet(dos::g_vfs.toHost("C:\\WINDOWS\\WIN.INI", true), c.s(0), c.s(1), c.a(2) ? v.c_str() : nullptr);
        return 1;
    });

    // ---------------------------------------------------------------- serial ports (modem play is not supported)
    for (const char* n : {"SetupComm", "GetCommMask", "SetCommMask", "GetCommState", "GetCommTimeouts", "SetCommTimeouts",
                          "SetCommBreak", "ClearCommBreak", "PurgeComm", "SetCommState", "ClearCommError",
                          "GetCommModemStatus", "EscapeCommFunction"}) {
        int argc = 1;
        std::string s = n;
        if (s == "SetupComm") argc = 3;
        else if (s == "GetCommMask" || s == "SetCommMask" || s == "GetCommState" || s == "GetCommTimeouts" ||
                 s == "SetCommTimeouts" || s == "PurgeComm" || s == "SetCommState" || s == "GetCommModemStatus" ||
                 s == "EscapeCommFunction") argc = 2;
        else if (s == "ClearCommError") argc = 3;
        defineApi(K, n, argc, [](Call&) -> uint32_t { setLastError(6); return 0; });
    }
    defineApi(K, "PeekNamedPipe", 6, [](Call&) -> uint32_t { return 0; });
    defineApi(K, "GetOverlappedResult", 4, [](Call&) -> uint32_t { return 0; });
    defineApi(K, "WriteConsoleA", 5, [](Call& c) -> uint32_t {
        std::string s((const char*)mem->ptr(c.a(1)), std::min<uint32_t>(c.a(2), 1024));
        log("console: %s", s.c_str());
        if (c.a(3)) mem->wd(c.a(3), c.a(2));
        return 1;
    });
}

}  // namespace emu

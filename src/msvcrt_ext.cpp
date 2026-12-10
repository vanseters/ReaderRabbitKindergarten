// MSVCRT.DLL, continued: the C library that MFC42.DLL and rrk32.exe import. Unlike Clifford.exe, both
// link the Visual C++ runtime dynamically, so memory, strings, the multibyte (_mbs*) functions, math, time,
// stdio streams and directory searches all come from here. Multibyte functions treat text as single-byte
// (code page 1252), as on an English Windows.
#include <algorithm>
#include <cctype>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <map>
#include <memory>
#include <vector>

#include "emu.h"
#include "vfs.h"

namespace fs = std::filesystem;

namespace emu {

std::string formatPrintf(const std::string& fmt, uint32_t argp);

static double argDouble(Call& c, int i) {
    uint64_t b = (uint64_t)c.a(i) | ((uint64_t)c.a(i + 1) << 32);
    double d;
    memcpy(&d, &b, 8);
    return d;
}
static void retDouble(double d) { cpu->fpu.push(d); }

static uint32_t g_errno = 0, g_doserrno = 0, g_mbctype = 0, g_argc = 0, g_argv = 0, g_tm = 0;

// guest struct tm <-> host
static void tmToGuest(uint32_t p, const struct tm& t) {
    int v[9] = {t.tm_sec, t.tm_min, t.tm_hour, t.tm_mday, t.tm_mon, t.tm_year, t.tm_wday, t.tm_yday, t.tm_isdst};
    for (int i = 0; i < 9; i++) mem->wd(p + 4 * i, (uint32_t)v[i]);
}
static struct tm tmFromGuest(uint32_t p) {
    struct tm t{};
    int* f[9] = {&t.tm_sec, &t.tm_min, &t.tm_hour, &t.tm_mday, &t.tm_mon, &t.tm_year, &t.tm_wday, &t.tm_yday, &t.tm_isdst};
    for (int i = 0; i < 9; i++) *f[i] = (int32_t)mem->rd(p + 4 * i);
    return t;
}

// stdio streams over Win32 file handles (MFC's CStdioFile opens files with CreateFile, then _fdopen)
struct Stream {
    uint32_t handle = 0;
    bool eof = false, err = false;
    std::vector<uint8_t> unread;
};
static std::map<uint32_t, Stream> g_streams;  // guest FILE* -> stream

static uint32_t k32(const char* name, std::initializer_list<uint32_t> args) {
    uint32_t fn = apiAddress("kernel32.dll", name);
    return fn ? cpu->call(fn, args) : 0;
}

static uint32_t streamRead(Stream& s, uint32_t buf, uint32_t n) {
    uint32_t got = 0, scratch = alloc(4);
    if (!k32("ReadFile", {s.handle, buf, n, scratch, 0})) s.err = true;
    got = mem->rd(scratch);
    free(scratch);
    if (got < n) s.eof = true;
    return got;
}

// _findfirst / _findnext
struct FindC {
    std::string dir;
    std::vector<std::string> names;
    size_t next = 0;
};
static std::map<uint32_t, FindC> g_finds;
static uint32_t g_nextFind = 1;

static bool wild(const char* p, const char* s) {
    if (!*p) return !*s;
    if (*p == '*') return wild(p + 1, s) || (*s && wild(p, s + 1));
    if (!*s) return false;
    if (*p == '?' || toupper((unsigned char)*p) == toupper((unsigned char)*s)) return wild(p + 1, s + 1);
    return false;
}

static void fillFinddata(uint32_t fd, const FindC& f, const std::string& name) {
    std::string d = f.dir.size() == 3 ? f.dir.substr(0, 2) : f.dir;
    std::string host = dos::g_vfs.toHost(d + "\\" + name);
    std::error_code ec;
    bool dir = fs::is_directory(host, ec);
    uint32_t size = dir ? 0 : (uint32_t)fs::file_size(host, ec);
    mem->wd(fd, dir ? 0x10 : 0x20);
    for (int i = 1; i <= 3; i++) mem->wd(fd + 4 * i, 890000000u);  // 1998
    mem->wd(fd + 16, size);
    mem->wstr(fd + 20, name.substr(0, 259));
}

static int mbcmp(uint32_t a, uint32_t b, uint32_t n, bool icase) {
    for (uint32_t i = 0; i < n; i++) {
        int x = mem->rb(a + i), y = mem->rb(b + i);
        if (icase) { x = tolower(x); y = tolower(y); }
        if (x != y) return x < y ? -1 : 1;
        if (!x) return 0;
    }
    return 0;
}

void registerMsvcrtExt() {
    const std::string M = "MSVCRT.dll";
    g_errno = alloc(4);
    g_doserrno = alloc(4);
    g_mbctype = alloc(260);  // no lead bytes (single-byte code page)
    g_argc = alloc(4);
    g_argv = alloc(8);
    g_tm = alloc(64);
    defineData(M, "_mbctype", g_mbctype);
    defineApi(M, "_errno", -0, [](Call&) -> uint32_t { return g_errno; });
    defineApi(M, "__doserrno", -0, [](Call&) -> uint32_t { return g_doserrno; });
    defineApi(M, "_setmbcp", -1, [](Call&) -> uint32_t { return 0; });
    defineApi(M, "__p___argc", -0, [](Call&) -> uint32_t {
        mem->wd(g_argc, 1);
        return g_argc;
    });
    defineApi(M, "__p___argv", -0, [](Call&) -> uint32_t {
        if (!mem->rd(g_argv)) {
            uint32_t v = alloc(8);
            mem->wd(v, allocString(g_image.path));
            mem->wd(g_argv, v);
        }
        return g_argv;
    });

    // _EH_prolog is called (not jumped to) with the frame's handler in EAX; it builds the C++ EH frame on the
    // caller's stack, so it has to be real x86 code rather than a native thunk.
    {
        static const uint8_t code[] = {0x6a, 0xff, 0x50, 0x64, 0xa1, 0, 0, 0, 0, 0x50, 0x8b, 0x44, 0x24, 0x0c, 0x64, 0x89,
                                       0x25, 0, 0, 0, 0, 0x89, 0x6c, 0x24, 0x0c, 0x8d, 0x6c, 0x24, 0x0c, 0x50, 0xc3};
        uint32_t a = alloc(sizeof code);
        mem->write(a, code, sizeof code);
        defineData(M, "_EH_prolog", a);
    }

    // ---- heap
    defineApi(M, "malloc", -1, [](Call& c) -> uint32_t { return alloc(c.a(0) ? c.a(0) : 1, false); });
    defineApi(M, "calloc", -2, [](Call& c) -> uint32_t { return alloc(std::max<uint32_t>(1, c.a(0) * c.a(1)), true); });
    defineApi(M, "free", -1, [](Call& c) -> uint32_t { if (c.a(0)) free(c.a(0)); return 0; });
    defineApi(M, "realloc", -2, [](Call& c) -> uint32_t {
        if (!c.a(1) && c.a(0)) { free(c.a(0)); return 0; }
        return realloc(c.a(0), c.a(1));
    });
    defineApi(M, "_msize", -1, [](Call& c) -> uint32_t { return allocSize(c.a(0)); });
    defineApi(M, "_expand", -2, [](Call& c) -> uint32_t { return resizeInPlace(c.a(0), c.a(1)) ? c.a(0) : 0; });

    // ---- memory and strings
    defineApi(M, "memset", -3, [](Call& c) -> uint32_t {
        if (c.a(2) && mem->valid(c.a(0), c.a(2))) memset(mem->ptr(c.a(0)), (int)(uint8_t)c.a(1), c.a(2));
        return c.a(0);
    });
    defineApi(M, "memcpy", -3, [](Call& c) -> uint32_t {
        uint32_t n = c.a(2);
        if (n && mem->valid(c.a(0), n) && mem->valid(c.a(1), n)) memmove(mem->ptr(c.a(0)), mem->ptr(c.a(1)), n);
        return c.a(0);
    });
    defineApi(M, "memcmp", -3, [](Call& c) -> uint32_t {
        uint32_t n = c.a(2);
        if (!n || !mem->valid(c.a(0), n) || !mem->valid(c.a(1), n)) return 0;
        int r = memcmp(mem->ptr(c.a(0)), mem->ptr(c.a(1)), n);
        return (uint32_t)(r < 0 ? -1 : r > 0 ? 1 : 0);
    });
    defineApi(M, "memchr", -3, [](Call& c) -> uint32_t {
        for (uint32_t i = 0; i < c.a(2); i++) if (mem->rb(c.a(0) + i) == (uint8_t)c.a(1)) return c.a(0) + i;
        return 0;
    });
    defineApi(M, "strlen", -1, [](Call& c) -> uint32_t {
        uint32_t p = c.a(0), n = 0;
        while (mem->rb(p + n)) n++;
        return n;
    });
    defineApi(M, "strcpy", -2, [](Call& c) -> uint32_t {
        uint32_t d = c.a(0), s = c.a(1);
        for (uint32_t i = 0;; i++) { uint8_t ch = mem->rb(s + i); mem->wb(d + i, ch); if (!ch) break; }
        return d;
    });
    defineApi(M, "strncpy", -3, [](Call& c) -> uint32_t {
        uint32_t d = c.a(0), s = c.a(1), n = c.a(2), i = 0;
        for (; i < n; i++) { uint8_t ch = mem->rb(s + i); mem->wb(d + i, ch); if (!ch) break; }
        for (; i < n; i++) mem->wb(d + i, 0);
        return d;
    });
    defineApi(M, "strstr", -2, [](Call& c) -> uint32_t {
        std::string h = c.s(0), n = c.s(1);
        size_t p = h.find(n);
        return p == std::string::npos ? 0 : c.a(0) + (uint32_t)p;
    });
    defineApi(M, "_strdup", -1, [](Call& c) -> uint32_t { return c.a(0) ? allocString(c.s(0)) : 0; });
    defineApi(M, "_strlwr", -1, [](Call& c) -> uint32_t {
        for (uint32_t p = c.a(0); mem->rb(p); p++) mem->wb(p, (uint8_t)tolower(mem->rb(p)));
        return c.a(0);
    });
    defineApi(M, "_strupr", -1, [](Call& c) -> uint32_t {
        for (uint32_t p = c.a(0); mem->rb(p); p++) mem->wb(p, (uint8_t)toupper(mem->rb(p)));
        return c.a(0);
    });
    defineApi(M, "wcslen", -1, [](Call& c) -> uint32_t {
        uint32_t n = 0;
        while (mem->rw(c.a(0) + 2 * n)) n++;
        return n;
    });
    defineApi(M, "wcscpy", -2, [](Call& c) -> uint32_t {
        for (uint32_t i = 0;; i++) { uint16_t w = mem->rw(c.a(1) + 2 * i); mem->ww(c.a(0) + 2 * i, w); if (!w) break; }
        return c.a(0);
    });
    defineApi(M, "vsprintf", -3, [](Call& c) -> uint32_t {
        std::string s = formatPrintf(c.s(1), c.a(2));
        mem->wstr(c.a(0), s);
        return (uint32_t)s.size();
    });
    defineApi(M, "swprintf", -2, [](Call& c) -> uint32_t {
        std::string f;
        for (uint32_t i = 0;; i++) { uint16_t w = mem->rw(c.a(1) + 2 * i); if (!w) break; f += w < 256 ? (char)w : '?'; }
        std::string s = formatPrintf(f, c.c.r[cpu::ESP] + 12);  // (%s arguments are taken as narrow strings)
        for (size_t i = 0; i < s.size(); i++) mem->ww(c.a(0) + 2 * (uint32_t)i, (uint8_t)s[i]);
        mem->ww(c.a(0) + 2 * (uint32_t)s.size(), 0);
        return (uint32_t)s.size();
    });
    auto itoaFn = [](uint32_t buf, int64_t v, uint32_t radix, bool neg) {
        std::string s;
        uint64_t u = neg && v < 0 ? (uint64_t)(-v) : (uint64_t)v;
        if (radix < 2 || radix > 36) radix = 10;
        do { int d = (int)(u % radix); s.insert(s.begin(), (char)(d < 10 ? '0' + d : 'a' + d - 10)); u /= radix; } while (u);
        if (neg && v < 0) s.insert(s.begin(), '-');
        mem->wstr(buf, s);
        return buf;
    };
    defineApi(M, "_itoa", -3, [itoaFn](Call& c) -> uint32_t { return itoaFn(c.a(1), (int32_t)c.a(0), c.a(2), c.a(2) == 10); });
    defineApi(M, "_ltoa", -3, [itoaFn](Call& c) -> uint32_t { return itoaFn(c.a(1), (int32_t)c.a(0), c.a(2), c.a(2) == 10); });
    defineApi(M, "_ultoa", -3, [itoaFn](Call& c) -> uint32_t { return itoaFn(c.a(1), (int64_t)c.a(0), c.a(2), false); });
    defineApi(M, "atol", -1, [](Call& c) -> uint32_t { return (uint32_t)atol(c.s(0).c_str()); });
    defineApi(M, "atof", -1, [](Call& c) -> uint32_t { retDouble(atof(c.s(0).c_str())); return 0; });
    defineApi(M, "strtod", -2, [](Call& c) -> uint32_t {
        std::string s = c.s(0);
        char* end = nullptr;
        double d = strtod(s.c_str(), &end);
        if (c.a(1)) mem->wd(c.a(1), c.a(0) + (uint32_t)(end - s.c_str()));
        retDouble(d);
        return 0;
    });
    defineApi(M, "strtol", -3, [](Call& c) -> uint32_t {
        std::string s = c.s(0);
        char* end = nullptr;
        long long v = strtoll(s.c_str(), &end, (int)c.a(2));
        if (c.a(1)) mem->wd(c.a(1), c.a(0) + (uint32_t)(end - s.c_str()));
        return (uint32_t)(int32_t)std::max<long long>(INT_MIN, std::min<long long>(INT_MAX, v));
    });
    defineApi(M, "strtoul", -3, [](Call& c) -> uint32_t {
        std::string s = c.s(0);
        char* end = nullptr;
        unsigned long long v = strtoull(s.c_str(), &end, (int)c.a(2));
        if (c.a(1)) mem->wd(c.a(1), c.a(0) + (uint32_t)(end - s.c_str()));
        return (uint32_t)std::min<unsigned long long>(UINT_MAX, v);
    });
    defineApi(M, "abs", -1, [](Call& c) -> uint32_t { return (uint32_t)std::abs((int32_t)c.a(0)); });
    defineApi(M, "labs", -1, [](Call& c) -> uint32_t { return (uint32_t)std::abs((int32_t)c.a(0)); });
    defineApi(M, "isdigit", -1, [](Call& c) -> uint32_t { int ch = (int)c.a(0); return ch >= '0' && ch <= '9' ? 4 : 0; });
    defineApi(M, "isalnum", -1, [](Call& c) -> uint32_t { int ch = (int)c.a(0); return ch >= 0 && ch < 128 && isalnum(ch) ? 0x107 : 0; });
    defineApi(M, "isspace", -1, [](Call& c) -> uint32_t { int ch = (int)c.a(0); return ch == ' ' || (ch >= 9 && ch <= 13) ? 8 : 0; });

    // ---- multibyte strings (single-byte code page)
    defineApi(M, "_mbsnbicmp", -3, [](Call& c) -> uint32_t { return (uint32_t)mbcmp(c.a(0), c.a(1), c.a(2), true); });
    defineApi(M, "_mbsnbcmp", -3, [](Call& c) -> uint32_t { return (uint32_t)mbcmp(c.a(0), c.a(1), c.a(2), false); });
    defineApi(M, "_mbsicmp", -2, [](Call& c) -> uint32_t { return (uint32_t)mbcmp(c.a(0), c.a(1), UINT32_MAX, true); });
    defineApi(M, "_mbscmp", -2, [](Call& c) -> uint32_t { return (uint32_t)mbcmp(c.a(0), c.a(1), UINT32_MAX, false); });
    defineApi(M, "_mbsinc", -1, [](Call& c) -> uint32_t { return c.a(0) + 1; });
    defineApi(M, "_mbsdec", -2, [](Call& c) -> uint32_t { return c.a(1) > c.a(0) ? c.a(1) - 1 : 0; });
    defineApi(M, "_mbclen", -1, [](Call&) -> uint32_t { return 1; });
    defineApi(M, "_ismbcspace", -1, [](Call& c) -> uint32_t { uint32_t ch = c.a(0); return ch == ' ' || (ch >= 9 && ch <= 13); });
    defineApi(M, "_ismbcdigit", -1, [](Call& c) -> uint32_t { uint32_t ch = c.a(0); return ch >= '0' && ch <= '9'; });
    defineApi(M, "_mbsstr", -2, [](Call& c) -> uint32_t {
        std::string h = c.s(0), n = c.s(1);
        size_t p = h.find(n);
        return p == std::string::npos ? 0 : c.a(0) + (uint32_t)p;
    });
    defineApi(M, "_mbschr", -2, [](Call& c) -> uint32_t {
        for (uint32_t p = c.a(0);; p++) {
            uint8_t ch = mem->rb(p);
            if (ch == (uint8_t)c.a(1)) return p;
            if (!ch) return 0;
        }
    });
    defineApi(M, "_mbsrchr", -2, [](Call& c) -> uint32_t {
        uint32_t last = 0;
        for (uint32_t p = c.a(0);; p++) {
            uint8_t ch = mem->rb(p);
            if (ch == (uint8_t)c.a(1)) last = p;
            if (!ch) return last;
        }
    });
    defineApi(M, "_mbscspn", -2, [](Call& c) -> uint32_t { std::string s = c.s(0); return (uint32_t)strcspn(s.c_str(), c.s(1).c_str()); });
    defineApi(M, "_mbsspn", -2, [](Call& c) -> uint32_t { std::string s = c.s(0); return (uint32_t)strspn(s.c_str(), c.s(1).c_str()); });
    defineApi(M, "_mbspbrk", -2, [](Call& c) -> uint32_t {
        std::string s = c.s(0);
        const char* r = strpbrk(s.c_str(), c.s(1).c_str());
        return r ? c.a(0) + (uint32_t)(r - s.c_str()) : 0;
    });
    defineApi(M, "_mbsrev", -1, [](Call& c) -> uint32_t {
        std::string s = c.s(0);
        mem->wstr(c.a(0), std::string(s.rbegin(), s.rend()));
        return c.a(0);
    });
    defineApi(M, "_mbslwr", -1, [](Call& c) -> uint32_t {
        for (uint32_t p = c.a(0); mem->rb(p); p++) mem->wb(p, (uint8_t)tolower(mem->rb(p)));
        return c.a(0);
    });
    defineApi(M, "_mbsupr", -1, [](Call& c) -> uint32_t {
        for (uint32_t p = c.a(0); mem->rb(p); p++) mem->wb(p, (uint8_t)toupper(mem->rb(p)));
        return c.a(0);
    });

    // ---- math (double arguments on the stack, result in ST(0))
    defineApi(M, "ceil", -2, [](Call& c) -> uint32_t { retDouble(std::ceil(argDouble(c, 0))); return 0; });
    defineApi(M, "floor", -2, [](Call& c) -> uint32_t { retDouble(std::floor(argDouble(c, 0))); return 0; });
    defineApi(M, "fabs", -2, [](Call& c) -> uint32_t { retDouble(std::fabs(argDouble(c, 0))); return 0; });
    defineApi(M, "modf", -3, [](Call& c) -> uint32_t {
        double ip;
        double fr = std::modf(argDouble(c, 0), &ip);
        uint64_t b;
        memcpy(&b, &ip, 8);
        mem->wd(c.a(2), (uint32_t)b);
        mem->wd(c.a(2) + 4, (uint32_t)(b >> 32));
        retDouble(fr);
        return 0;
    });

    // ---- time
    defineApi(M, "localtime", -1, [](Call& c) -> uint32_t {
        time_t t = (time_t)(int32_t)mem->rd(c.a(0));
        struct tm r{};
#ifdef _WIN32
        localtime_s(&r, &t);
#else
        localtime_r(&t, &r);
#endif
        tmToGuest(g_tm, r);
        return g_tm;
    });
    defineApi(M, "gmtime", -1, [](Call& c) -> uint32_t {
        time_t t = (time_t)(int32_t)mem->rd(c.a(0));
        struct tm r{};
#ifdef _WIN32
        gmtime_s(&r, &t);
#else
        gmtime_r(&t, &r);
#endif
        tmToGuest(g_tm, r);
        return g_tm;
    });
    defineApi(M, "mktime", -1, [](Call& c) -> uint32_t {
        struct tm t = tmFromGuest(c.a(0));
        time_t r = mktime(&t);
        tmToGuest(c.a(0), t);
        return (uint32_t)(int32_t)r;
    });
    defineApi(M, "strftime", -4, [](Call& c) -> uint32_t {
        struct tm t = tmFromGuest(c.a(3));
        std::vector<char> b(std::max<uint32_t>(c.a(1), 1) + 1);
        size_t n = strftime(b.data(), c.a(1), c.s(2).c_str(), &t);
        if (n) mem->write(c.a(0), b.data(), (uint32_t)n + 1);
        return (uint32_t)n;
    });

    // ---- threads: the game is single-threaded; MFC only starts threads on request
    defineApi(M, "_beginthreadex", -6, [](Call&) -> uint32_t {
        log("_beginthreadex: threads are not supported");
        return 0;
    });
    defineApi(M, "_endthreadex", -1, [](Call& c) -> uint32_t { c.c.fault = "_endthreadex"; return 0; });

    // ---- paths, directories
    defineApi(M, "_splitpath", -5, [](Call& c) -> uint32_t {
        std::string p = c.s(0), drive, dir, fname, ext;
        if (p.size() >= 2 && p[1] == ':') { drive = p.substr(0, 2); p = p.substr(2); }
        size_t sl = p.find_last_of("\\/");
        if (sl != std::string::npos) { dir = p.substr(0, sl + 1); p = p.substr(sl + 1); }
        size_t dot = p.find_last_of('.');
        if (dot != std::string::npos) { ext = p.substr(dot); p = p.substr(0, dot); }
        fname = p;
        if (c.a(1)) mem->wstr(c.a(1), drive);
        if (c.a(2)) mem->wstr(c.a(2), dir);
        if (c.a(3)) mem->wstr(c.a(3), fname);
        if (c.a(4)) mem->wstr(c.a(4), ext);
        return 0;
    });
    defineApi(M, "_fullpath", -3, [](Call& c) -> uint32_t {
        std::string a = dos::g_vfs.absolute(c.s(1));
        uint32_t buf = c.a(0);
        if (!buf) buf = alloc((uint32_t)a.size() + 1);
        else if (a.size() + 1 > c.a(2)) return 0;
        mem->wstr(buf, a);
        return buf;
    });
    defineApi(M, "_mkdir", -1, [](Call& c) -> uint32_t {
        std::string h = dos::g_vfs.toHost(c.s(0), true);
        std::error_code ec;
        if (h.empty() || dos::g_vfs.exists(c.s(0))) { mem->wd(g_errno, 17); return (uint32_t)-1; }
        fs::create_directory(h, ec);
        return ec ? (uint32_t)-1 : 0;
    });
    defineApi(M, "_rmdir", -1, [](Call& c) -> uint32_t {
        std::string h = dos::g_vfs.toHost(c.s(0));
        std::error_code ec;
        return !h.empty() && fs::remove(h, ec) ? 0 : (uint32_t)-1;
    });
    defineApi(M, "_findfirst", -2, [](Call& c) -> uint32_t {
        std::string pat = dos::g_vfs.absolute(c.s(0));
        size_t sl = pat.find_last_of('\\');
        FindC f;
        f.dir = pat.substr(0, sl == 2 ? 3 : sl);
        std::string mask = pat.substr(sl + 1);
        for (auto& n : dos::g_vfs.list(f.dir))
            if (mask == "*.*" || mask == "*" || wild(mask.c_str(), n.c_str())) f.names.push_back(n);
        if (f.names.empty()) { mem->wd(g_errno, 2); return (uint32_t)-1; }
        fillFinddata(c.a(1), f, f.names[0]);
        f.next = 1;
        uint32_t h = g_nextFind++;
        g_finds[h] = f;
        return h;
    });
    defineApi(M, "_findnext", -2, [](Call& c) -> uint32_t {
        auto it = g_finds.find(c.a(0));
        if (it == g_finds.end() || it->second.next >= it->second.names.size()) { mem->wd(g_errno, 2); return (uint32_t)-1; }
        fillFinddata(c.a(1), it->second, it->second.names[it->second.next++]);
        return 0;
    });
    defineApi(M, "_findclose", -1, [](Call& c) -> uint32_t { g_finds.erase(c.a(0)); return 0; });

    // ---- stdio streams over Win32 handles
    defineApi(M, "_open_osfhandle", -2, [](Call& c) -> uint32_t { return c.a(0); });  // fd == the Win32 handle
    defineApi(M, "_get_osfhandle", -1, [](Call& c) -> uint32_t { return c.a(0); });
    defineApi(M, "_fdopen", -2, [](Call& c) -> uint32_t {
        uint32_t f = alloc(32);
        g_streams[f].handle = c.a(0);
        return f;
    });
    defineApi(M, "fclose", -1, [](Call& c) -> uint32_t {
        auto it = g_streams.find(c.a(0));
        if (it == g_streams.end()) return (uint32_t)-1;
        k32("CloseHandle", {it->second.handle});
        g_streams.erase(it);
        free(c.a(0));
        return 0;
    });
    defineApi(M, "fflush", -1, [](Call&) -> uint32_t { return 0; });
    defineApi(M, "clearerr", -1, [](Call& c) -> uint32_t {
        auto it = g_streams.find(c.a(0));
        if (it != g_streams.end()) it->second.eof = it->second.err = false;
        return 0;
    });
    defineApi(M, "fread", -4, [](Call& c) -> uint32_t {
        auto it = g_streams.find(c.a(3));
        uint32_t n = c.a(1) * c.a(2);
        if (it == g_streams.end() || !n) return 0;
        return streamRead(it->second, c.a(0), n) / c.a(1);
    });
    defineApi(M, "fwrite", -4, [](Call& c) -> uint32_t {
        auto it = g_streams.find(c.a(3));
        uint32_t n = c.a(1) * c.a(2);
        if (it == g_streams.end() || !n) return 0;
        uint32_t scratch = alloc(4);
        k32("WriteFile", {it->second.handle, c.a(0), n, scratch, 0});
        uint32_t w = mem->rd(scratch);
        free(scratch);
        return w / c.a(1);
    });
    defineApi(M, "fputs", -2, [](Call& c) -> uint32_t {
        auto it = g_streams.find(c.a(1));
        if (it == g_streams.end()) return (uint32_t)-1;
        std::string s = c.s(0), out;
        for (char ch : s) { if (ch == '\n') out += '\r'; out += ch; }  // text mode
        uint32_t buf = allocString(out), scratch = alloc(4);
        k32("WriteFile", {it->second.handle, buf, (uint32_t)out.size(), scratch, 0});
        free(scratch);
        free(buf);
        return 0;
    });
    defineApi(M, "fgets", -3, [](Call& c) -> uint32_t {
        auto it = g_streams.find(c.a(2));
        if (it == g_streams.end() || (int32_t)c.a(1) <= 1) return 0;
        Stream& s = it->second;
        uint32_t buf = alloc(4), n = 0;
        while (n + 1 < c.a(1)) {
            if (streamRead(s, buf, 1) != 1) break;
            uint8_t ch = mem->rb(buf);
            if (ch == '\r') continue;  // text mode
            mem->wb(c.a(0) + n++, ch);
            if (ch == '\n') break;
        }
        free(buf);
        if (!n) return 0;
        mem->wb(c.a(0) + n, 0);
        return c.a(0);
    });
    defineApi(M, "fseek", -3, [](Call& c) -> uint32_t {
        auto it = g_streams.find(c.a(0));
        if (it == g_streams.end()) return (uint32_t)-1;
        it->second.eof = false;
        return k32("SetFilePointer", {it->second.handle, c.a(1), 0, c.a(2)}) == 0xffffffffu ? (uint32_t)-1 : 0;
    });
    defineApi(M, "ftell", -1, [](Call& c) -> uint32_t {
        auto it = g_streams.find(c.a(0));
        if (it == g_streams.end()) return (uint32_t)-1;
        return k32("SetFilePointer", {it->second.handle, 0, 0, 1});
    });
}

}  // namespace emu

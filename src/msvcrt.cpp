// MSVCRT.DLL: start-up, exit, exceptions, printf formatting and a few string, math and file functions.
// The rest of the C library that MFC42.DLL and rrk32.exe import is in msvcrt_ext.cpp.
#include <cctype>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <vector>

#include "emu.h"
#include "vfs.h"

namespace fs = std::filesystem;

namespace emu {

// ------------------------------------------------------------------------------------------ printf
// C printf formatting with arguments read from guest memory (cdecl varargs at argp).
std::string formatPrintf(const std::string& fmt, uint32_t argp) {
    std::string out;
    auto next32 = [&]() { uint32_t v = mem->rd(argp); argp += 4; return v; };
    auto nextDouble = [&]() {
        double d;
        uint32_t lo = next32(), hi = next32();
        uint64_t b = ((uint64_t)hi << 32) | lo;
        memcpy(&d, &b, 8);
        return d;
    };
    for (size_t i = 0; i < fmt.size(); i++) {
        char ch = fmt[i];
        if (ch != '%') { out += ch; continue; }
        size_t start = i++;
        if (i >= fmt.size()) break;
        if (fmt[i] == '%') { out += '%'; continue; }
        std::string spec = "%";
        while (i < fmt.size() && strchr("-+ #0", fmt[i])) spec += fmt[i++];
        if (i < fmt.size() && fmt[i] == '*') { spec += std::to_string((int32_t)next32()); i++; }
        else while (i < fmt.size() && isdigit((unsigned char)fmt[i])) spec += fmt[i++];
        if (i < fmt.size() && fmt[i] == '.') {
            spec += fmt[i++];
            if (i < fmt.size() && fmt[i] == '*') { spec += std::to_string((int32_t)next32()); i++; }
            else while (i < fmt.size() && isdigit((unsigned char)fmt[i])) spec += fmt[i++];
        }
        bool i64 = false;
        while (i < fmt.size() && strchr("hlLwI", fmt[i])) {
            if (fmt[i] == 'I' && fmt.compare(i, 3, "I64") == 0) { i64 = true; i += 3; continue; }
            i++;
        }
        if (i >= fmt.size()) break;
        char conv = fmt[i];
        char buf[512];
        switch (conv) {
            case 'd': case 'i': {
                if (i64) { uint64_t lo = next32(), hi = next32(); snprintf(buf, sizeof buf, (spec + "lld").c_str(), (long long)(lo | (hi << 32))); }
                else snprintf(buf, sizeof buf, (spec + "d").c_str(), (int32_t)next32());
                out += buf;
                break;
            }
            case 'u': case 'x': case 'X': case 'o': {
                if (i64) { uint64_t lo = next32(), hi = next32(); snprintf(buf, sizeof buf, (spec + "ll" + conv).c_str(), (unsigned long long)(lo | (hi << 32))); }
                else snprintf(buf, sizeof buf, (spec + conv).c_str(), (unsigned)next32());
                out += buf;
                break;
            }
            case 'c': snprintf(buf, sizeof buf, (spec + "c").c_str(), (int)(uint8_t)next32()); out += buf; break;
            case 'p': snprintf(buf, sizeof buf, "%08X", (unsigned)next32()); out += buf; break;
            case 's': case 'S': {
                uint32_t p = next32();
                std::string s = p ? mem->str(p, 100000) : "(null)";
                std::string f = spec + "s";
                std::vector<char> b(s.size() + 600);
                snprintf(b.data(), b.size(), f.c_str(), s.c_str());
                out += b.data();
                break;
            }
            case 'e': case 'E': case 'f': case 'g': case 'G': {
                snprintf(buf, sizeof buf, (spec + conv).c_str(), nextDouble());
                out += buf;
                break;
            }
            case 'n': mem->wd(next32(), (uint32_t)out.size()); break;
            default: out += fmt.substr(start, i - start + 1); break;
        }
    }
    return out;
}

// ------------------------------------------------------------------------------------------ module
static uint32_t g_randSeed = 1;
static std::vector<uint32_t> g_onexit;
static uint32_t g_acmdln = 0, g_adjustFdiv = 0, g_fmode = 0, g_commode = 0;

// exit(): the atexit / static-destructor list runs, with a time limit (one of the game's destructors never
// returns; on Windows the process is torn down regardless).
}  // namespace emu
extern uint64_t g_exitDeadline;
namespace emu {
void runOnExit() {
    auto list = g_onexit;
    g_onexit.clear();
    g_exitDeadline = nowMs() + 2000;
    for (auto it = list.rbegin(); it != list.rend(); ++it) {
        if (cpu->halted || !cpu->fault.empty()) break;
        cpu->call(*it, {});
    }
}

void registerMsvcrtExt();
void registerMsvcrt() {
    registerMsvcrtExt();
    const std::string M = "MSVCRT.dll";
    // data exports: guest variables
    g_acmdln = alloc(4);
    g_adjustFdiv = alloc(4);
    g_fmode = alloc(4);
    g_commode = alloc(4);
    mem->wd(g_acmdln, SCRATCH);  // the command line written by setupProcess
    defineData(M, "_acmdln", g_acmdln);
    defineData(M, "_adjust_fdiv", g_adjustFdiv);

    defineApi(M, "__set_app_type", -1, [](Call&) -> uint32_t { return 0; });
    defineApi(M, "__setusermatherr", -1, [](Call&) -> uint32_t { return 0; });
    defineApi(M, "__p__fmode", -1, [](Call&) -> uint32_t { return g_fmode; });
    defineApi(M, "__p__commode", -1, [](Call&) -> uint32_t { return g_commode; });
    defineApi(M, "_controlfp", -1, [](Call& c) -> uint32_t {
        static uint32_t cw = 0x0009001f;
        cw = (cw & ~c.a(1)) | (c.a(0) & c.a(1));
        return cw;
    });
    defineApi(M, "__getmainargs", -1, [](Call& c) -> uint32_t {
        // argc, argv, envp from the command line (simple whitespace/quote splitting)
        std::string cmd = mem->str(SCRATCH);
        std::vector<std::string> args;
        std::string cur;
        bool q = false, any = false;
        for (char ch : cmd) {
            if (ch == '"') { q = !q; any = true; continue; }
            if (!q && (ch == ' ' || ch == '\t')) { if (any) args.push_back(cur); cur.clear(); any = false; continue; }
            cur += ch;
            any = true;
        }
        if (any) args.push_back(cur);
        uint32_t argv = alloc(4 * ((uint32_t)args.size() + 1));
        for (size_t i = 0; i < args.size(); i++) mem->wd(argv + 4 * (uint32_t)i, allocString(args[i]));
        uint32_t envp = alloc(4);
        mem->wd(c.a(0), (uint32_t)args.size());
        mem->wd(c.a(1), argv);
        mem->wd(c.a(2), envp);
        return 0;
    });
    defineApi(M, "_initterm", -2, [](Call& c) -> uint32_t {
        for (uint32_t p = c.a(0); p < c.a(1); p += 4) {
            uint32_t fn = mem->rd(p);
            if (fn) cpu->call(fn, {});
            if (!cpu->fault.empty() || cpu->halted) break;
        }
        return 0;
    });
    defineApi(M, "_onexit", -1, [](Call& c) -> uint32_t { g_onexit.push_back(c.a(0)); return c.a(0); });
    defineApi(M, "__dllonexit", -3, [](Call& c) -> uint32_t { g_onexit.push_back(c.a(0)); return c.a(0); });
    defineApi(M, "exit", -1, [](Call& c) -> uint32_t {
        log("exit(%d)", (int)c.a(0));
        runOnExit();
        requestQuit((int)c.a(0));
        return 0;
    });
    defineApi(M, "_exit", -1, [](Call& c) -> uint32_t { requestQuit((int)c.a(0)); return 0; });
    defineApi(M, "abort", -0, [](Call& c) -> uint32_t { c.c.fault = "the game called abort()"; return 0; });
    defineApi(M, "?terminate@@YAXXZ", -0, [](Call& c) -> uint32_t { c.c.fault = "the game called terminate()"; return 0; });
    defineApi(M, "_purecall", -0, [](Call& c) -> uint32_t { c.c.fault = "pure virtual function call"; return 0; });
    defineApi(M, "_XcptFilter", -2, [](Call&) -> uint32_t { return 0; });
    // Structured / C++ exception handling is not emulated: these are only reached when an exception is
    // raised, which the game does not do in normal play.
    defineApi(M, "_except_handler3", -4, [](Call&) -> uint32_t { return 1; });
    defineApi(M, "__CxxFrameHandler", -4, [](Call&) -> uint32_t { return 1; });
    defineApi(M, "_CxxThrowException", 2, [](Call& c) -> uint32_t {
        std::string what = "C++ exception";
        uint32_t ti = c.a(1);  // _ThrowInfo -> catchable type array -> type descriptor name
        if (ti && mem->valid(ti, 16)) {
            uint32_t cta = mem->rd(ti + 12);
            if (cta && mem->valid(cta, 8)) {
                uint32_t ct = mem->rd(cta + 4);
                if (ct && mem->valid(ct, 8)) {
                    uint32_t td = mem->rd(ct + 4);
                    if (td && mem->valid(td, 12)) what += " " + mem->str(td + 8, 100);
                }
            }
        }
        c.c.fault = "the game threw a " + what;
        return 0;
    });
    defineApi(M, "?_query_new_handler@@YAP6AHI@ZXZ", -0, [](Call&) -> uint32_t { return 0; });
    defineApi(M, "?_query_new_mode@@YAHXZ", -0, [](Call&) -> uint32_t { return 0; });
    defineApi(M, "??1type_info@@UAE@XZ", 0, [](Call&) -> uint32_t { return 0; });  // thiscall destructor

    // ---- strings and conversions
    defineApi(M, "sprintf", -2, [](Call& c) -> uint32_t {
        std::string s = formatPrintf(c.s(1), c.c.r[cpu::ESP] + 12);
        mem->wstr(c.a(0), s);
        return (uint32_t)s.size();
    });
    defineApi(M, "strncmp", -3, [](Call& c) -> uint32_t {
        uint32_t a = c.a(0), b = c.a(1), n = c.a(2);
        for (uint32_t i = 0; i < n; i++) {
            uint8_t x = mem->rb(a + i), y = mem->rb(b + i);
            if (x != y) return x < y ? (uint32_t)-1 : 1;
            if (!x) break;
        }
        return 0;
    });
    defineApi(M, "_stricmp", -2, [](Call& c) -> uint32_t {
        uint32_t a = c.a(0), b = c.a(1);
        for (uint32_t i = 0;; i++) {
            int x = tolower(mem->rb(a + i)), y = tolower(mem->rb(b + i));
            if (x != y) return x < y ? (uint32_t)-1 : 1;
            if (!x) return 0;
        }
    });
    defineApi(M, "memmove", -3, [](Call& c) -> uint32_t {
        uint32_t n = c.a(2);
        if (n && mem->valid(c.a(0), n) && mem->valid(c.a(1), n)) memmove(mem->ptr(c.a(0)), mem->ptr(c.a(1)), n);
        return c.a(0);
    });
    defineApi(M, "atoi", -1, [](Call& c) -> uint32_t { return (uint32_t)atoi(c.s(0).c_str()); });
    defineApi(M, "isgraph", -1, [](Call& c) -> uint32_t { int ch = (int)c.a(0); return ch > 0x20 && ch < 0x7f ? 0x17 : 0; });
    defineApi(M, "setlocale", -2, [](Call&) -> uint32_t {
        static uint32_t s = 0;
        if (!s) s = allocString("C");
        return s;
    });
    defineApi(M, "wcstombs", -3, [](Call& c) -> uint32_t {
        uint32_t d = c.a(0), s = c.a(1), n = c.a(2), i = 0;
        for (;; i++) {
            uint16_t w = mem->rw(s + 2 * i);
            if (!w) break;
            if (d) { if (i >= n) break; mem->wb(d + i, w < 256 ? (uint8_t)w : '?'); }
        }
        if (d && i < n) mem->wb(d + i, 0);
        return i;
    });
    defineApi(M, "srand", -1, [](Call& c) -> uint32_t { g_randSeed = c.a(0); return 0; });
    defineApi(M, "rand", -0, [](Call&) -> uint32_t {
        g_randSeed = g_randSeed * 214013u + 2531011u;
        return (g_randSeed >> 16) & 0x7fff;
    });
    defineApi(M, "time", -1, [](Call& c) -> uint32_t {
        uint32_t t = (uint32_t)::time(nullptr);
        if (c.a(0)) mem->wd(c.a(0), t);
        return t;
    });
    defineApi(M, "difftime", -2, [](Call& c) -> uint32_t {  // returns a double in ST(0)
        cpu->fpu.push((double)(int32_t)c.a(0) - (double)(int32_t)c.a(1));
        return 0;
    });
    defineApi(M, "_kbhit", -0, [](Call&) -> uint32_t { return 0; });

    // ---- x87 helpers: arguments and result on the FPU stack
    defineApi(M, "_CIpow", 0, [](Call&) -> uint32_t {
        double y = cpu->fpu.pop(), x = cpu->fpu.pop();
        cpu->fpu.push(std::pow(x, y));
        return 0;
    });
    defineApi(M, "_CIacos", 0, [](Call&) -> uint32_t {
        double x = cpu->fpu.pop();
        cpu->fpu.push(std::acos(x));
        return 0;
    });
    defineApi(M, "_ftol", 0, [](Call& c) -> uint32_t {
        double x = cpu->fpu.pop();
        int64_t v = std::isfinite(x) && std::fabs(x) < 9.2e18 ? (int64_t)x : INT64_MIN;  // truncation
        c.c.r[cpu::EDX] = (uint32_t)((uint64_t)v >> 32);
        return (uint32_t)v;
    });

    // ---- files
    defineApi(M, "_getcwd", -2, [](Call& c) -> uint32_t {
        std::string d = dos::g_vfs.cwd();
        uint32_t buf = c.a(0), n = c.a(1);
        if (!buf) buf = alloc((uint32_t)std::max<size_t>(n, d.size() + 1));
        else if (d.size() + 1 > n) return 0;
        mem->wstr(buf, d);
        return buf;
    });
    defineApi(M, "_unlink", -1, [](Call& c) -> uint32_t {
        std::string h = dos::g_vfs.toHost(c.s(0));
        std::error_code ec;
        return !h.empty() && fs::remove(h, ec) ? 0 : (uint32_t)-1;
    });
    defineApi(M, "rename", -2, [](Call& c) -> uint32_t {
        std::string a = dos::g_vfs.toHost(c.s(0)), b = dos::g_vfs.toHost(c.s(1), true);
        std::error_code ec;
        if (a.empty() || b.empty() || dos::g_vfs.exists(c.s(1))) return (uint32_t)-1;
        fs::rename(a, b, ec);
        return ec ? (uint32_t)-1 : 0;
    });
}

}  // namespace emu

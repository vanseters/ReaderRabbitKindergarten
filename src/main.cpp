// Reader Rabbit's Kindergarten for macOS and Windows: runs the original rrk32.exe (The Learning Company,
// 1998, "Typhoon" engine) with its own MFC42.DLL in a purpose-built Win32 environment.
//
// Environment variables for testing:
//   RRK_DATA=<dir>      use this data folder instead of the per-user one
//   RRK_HEADLESS=1      no window or sound device
//   RRK_SCRIPT=<file>   scripted input: wait <ms> | move x y | click x y [right] | down/up x y |
//                       key <name|vk> | type <text> | shot <file.bmp> | log <msg> | quit
//   RRK_LOG=<file>      log file (default: rrk.log in the data folder); RRK_TRACE=1 logs every API call
//   RRK_SPEED=<x>       clock multiplier for headless runs
//   RRK_ARGS=<args>     extra command line for the game
#include <SDL.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

#include "cpu.h"
#include "emu.h"
#include "host.h"
#include "importer.h"
#include "ui.h"
#include "vfs.h"

namespace fs = std::filesystem;

uint64_t g_exitDeadline = 0;  // set by MSVCRT exit()
namespace emu {
void setupProcess(const std::string& cmdLine);
void registerKernel32();
void registerAdvapi32();
void registerWinmm();
void registerWail();
extern bool g_inPeriodic;
extern char g_cdDrive;

static bool g_quit = false;
static int g_exitCode = 0;
std::function<void(uint32_t)> g_onClose;  // unset: the close button posts WM_CLOSE to the main window
bool quitRequested() { return g_quit; }
void requestQuit(int code) {
    g_quit = true;
    g_exitCode = code;
    if (cpu) cpu->halted = true;
}
int exitCode() { return g_exitCode; }
}  // namespace emu

namespace ui {
void registerMenuApi();
}

static const char* kTitle = "Reader Rabbit's Kindergarten";

static std::string dataDirectory() {
    if (const char* d = getenv("RRK_DATA")) return d;
    char* p = SDL_GetPrefPath("The Learning Company", "Reader Rabbit Kindergarten");
    std::string s = p ? p : "./rrk-data/";
    SDL_free(p);
    while (!s.empty() && (s.back() == '/' || s.back() == '\\')) s.pop_back();
    return s;
}

static void dumpState(cpu::CPU& c) {
    emu::log("CPU state: EIP=%08x EAX=%08x EBX=%08x ECX=%08x EDX=%08x ESI=%08x EDI=%08x EBP=%08x ESP=%08x FL=%08x",
             c.eip, c.r[cpu::EAX], c.r[cpu::EBX], c.r[cpu::ECX], c.r[cpu::EDX], c.r[cpu::ESI], c.r[cpu::EDI],
             c.r[cpu::EBP], c.r[cpu::ESP], c.flags);
    std::string st = "stack:";
    for (int i = 0; i < 16; i++) {
        char b[16];
        snprintf(b, sizeof b, " %08x", c.mem.rd(c.r[cpu::ESP] + 4 * i));
        st += b;
    }
    emu::log("%s", st.c_str());
}

int main(int argc, char** argv) {
    bool headless = getenv("RRK_HEADLESS") != nullptr;
    emu::g_trace = getenv("RRK_TRACE") != nullptr;
    if (!host::init(kTitle, headless)) {
        fprintf(stderr, "Could not start SDL: %s\n", SDL_GetError());
        return 1;
    }
    if (const char* s = getenv("RRK_SCRIPT")) host::loadScript(s);

    std::string data = dataDirectory();
    std::error_code ec;
    fs::create_directories(data, ec);
    if (argc >= 3 && std::string(argv[1]) == "--import") {  // command-line import (testing)
        std::string err;
        bool ok = importCD(argv[2], data, [](float f) { fprintf(stderr, "\rimporting %3d%%", (int)(f * 100)); }, err);
        fprintf(stderr, "\n%s\n", ok ? "imported" : err.c_str());
        host::shutdown();
        return ok ? 0 : 1;
    }
    if (argc >= 3 && std::string(argv[1]) == "--welcome-shot") {  // documentation/testing
        void welcomeShot(const std::string& path, const std::string& status);
        welcomeShot(argv[2], argc >= 4 ? argv[3] : "");
        host::shutdown();
        return 0;
    }
    if (!cdImported(data)) {
        if (headless || !runWelcome(data)) { host::shutdown(); return 0; }
    }
    prepareDrives(data);
    // A log in the data folder (replaced each launch), for diagnosing problems on other machines.
    if (const char* lf = getenv("RRK_LOG")) emu::setLogFile(lf);
    else emu::setLogFile(data + "/rrk.log");

    const std::string gameDir = kInstallDir;
    dos::g_vfs.drives['C'] = data + "/C";
    dos::g_vfs.drives['D'] = data + "/CD";
    emu::g_cdDrive = 'D';
    dos::g_vfs.curDrive = 'C';
    dos::g_vfs.curDir['C'] = gameDir.substr(2);
    dos::g_vfs.curDir['D'] = "";

    static cpu::Memory memory(emu::MEM_SIZE);
    static cpu::CPU proc(memory);
    emu::mem = &memory;
    emu::cpu = &proc;
    proc.log = [](const std::string& s) { emu::log("%s", s.c_str()); };

    emu::registerKernel32();
    emu::registerAdvapi32();
    emu::registerWinmm();
    emu::registerWail();
    emu::registerMsvcrt();
    emu::registerDdraw();
    ui::registerUser32();
    ui::registerGdi32();
    ui::registerComdlg32();
    emu::registerExtras();
    emu::registerWin32Ext();
    emu::registerOle32();
    emu::registerDsound();
    ui::fontInit();
    ui::gdiInitStock();
    ui::userInit();

    std::string err;
    const std::string exe = gameDir + "\\RRK32.EXE";
    {
        // identify the game build (FNV-1a over the whole file)
        FILE* f = fopen(dos::g_vfs.toHost(exe).c_str(), "rb");
        uint32_t h = 2166136261u;
        long size = 0;
        if (f) {
            int ch;
            while ((ch = fgetc(f)) != EOF) { h = (h ^ (uint32_t)ch) * 16777619u; size++; }
            fclose(f);
        }
        emu::log("Reader Rabbit port %s; rrk32.exe %ld bytes, FNV-1a %08x", DH_VERSION, size, h);
    }
    emu::setDllSearchPath({gameDir, "C:\\WINDOWS\\SYSTEM", "C:\\WINDOWS"});
    if (!emu::loadPE(dos::g_vfs.toHost(exe), exe, err)) {
        host::errorBox(kTitle, "Could not load the game: " + err);
        host::shutdown();
        return 1;
    }
    std::string cmd = "\"" + exe + "\"";
    if (const char* a = getenv("RRK_ARGS")) cmd += std::string(" ") + a;
    emu::setupProcess(cmd);
    emu::runDllEntryPoints();
    if (!proc.fault.empty()) {
        emu::log("FAULT in DLL start-up: %s", proc.fault.c_str());
        dumpState(proc);
        host::errorBox(kTitle, "The game could not start.\n\n" + proc.fault);
        host::shutdown();
        return 1;
    }
    emu::setupProcess(cmd);  // the DLL entry points ran on the same stack; start the EXE fresh

    host::showCursor(false);
    static bool stats = getenv("RRK_STATS") != nullptr;
    proc.periodic = [] {
        if (g_exitDeadline && emu::nowMs() > g_exitDeadline && !emu::quitRequested()) {
            emu::log("exit handlers did not finish (EIP %08x); quitting", emu::cpu->eip);
            emu::requestQuit(0);
            return;
        }
        // keep the window responsive while the game computes (AI turns); no guest callbacks here
        static uint64_t last = 0;
        uint64_t t = host::ticks();
        if (t - last >= 30) {
            last = t;
            // input is only queued here: handling it can call window procedures, which must not run
            // in the middle of a guest instruction
            emu::g_inPeriodic = true;
            ui::collectHostEvents();
            ui::present();
            emu::g_inPeriodic = false;
        }
        if (stats) {
            static uint64_t lastT = 0, lastI = 0;
            if (t - lastT >= 5000) {
                emu::log("stats: %.1f M instructions/s", (double)(emu::cpu->icount - lastI) / (double)(t - lastT) / 1000.0);
                lastT = t;
                lastI = emu::cpu->icount;
            }
        }
    };
    proc.run();

    int code = emu::exitCode();
    if (!proc.fault.empty() && !emu::quitRequested()) {
        emu::log("FAULT: %s", proc.fault.c_str());
        dumpState(proc);
        host::showCursor(true);
        host::errorBox(kTitle, "The game stopped unexpectedly.\n\n" + proc.fault + "\n\nDetails are in " + data + "/rrk.log");
        code = 1;
    }
    host::shutdown();
    return code;
}

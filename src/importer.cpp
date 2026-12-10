#include "importer.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

#include "host.h"

namespace fs = std::filesystem;

namespace {

struct Disc {
    std::ifstream f;
    int sectorSize = 2048, dataOffset = 0;
    bool open(const std::string& path, std::string& err) {
        std::string p = path;
        std::string lower = p;
        for (auto& c : lower) c = (char)tolower((unsigned char)c);
        if (lower.size() > 4 && lower.substr(lower.size() - 4) == ".cue") {
            std::ifstream cf(p);
            std::string line, bin;
            while (std::getline(cf, line)) {
                size_t a = line.find("FILE");
                if (a == std::string::npos) continue;
                size_t q1 = line.find('"', a), q2 = q1 == std::string::npos ? q1 : line.find('"', q1 + 1);
                if (q1 != std::string::npos && q2 != std::string::npos) bin = line.substr(q1 + 1, q2 - q1 - 1);
                else {
                    std::string rest = line.substr(a + 4);
                    size_t s = rest.find_first_not_of(' ');
                    size_t e = rest.find(' ', s);
                    bin = rest.substr(s, e - s);
                }
                break;
            }
            if (bin.empty()) { err = "The .cue file doesn't name a .bin file."; return false; }
            fs::path bp = fs::path(p).parent_path() / bin;
            if (!fs::exists(bp)) {
                // case-insensitive search in the same folder
                std::error_code ec;
                for (auto& e : fs::directory_iterator(fs::path(p).parent_path(), ec)) {
                    std::string n = e.path().filename().string(), b2 = bin;
                    for (auto& c : n) c = (char)tolower((unsigned char)c);
                    for (auto& c : b2) c = (char)tolower((unsigned char)c);
                    if (n == b2) { bp = e.path(); break; }
                }
            }
            p = bp.string();
        }
        f.open(p, std::ios::binary);
        if (!f) { err = "Could not open " + p; return false; }
        f.seekg(0, std::ios::end);
        uint64_t size = (uint64_t)f.tellg();
        f.seekg(0);
        unsigned char hdr[16] = {};
        f.read((char*)hdr, 16);
        static const unsigned char sync[12] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
        if (memcmp(hdr, sync, 12) == 0) {
            sectorSize = 2352;
            dataOffset = hdr[15] == 2 ? 24 : 16;
        } else if (size % 2352 == 0 && size % 2048 != 0) {
            sectorSize = 2352;
            dataOffset = 16;
        }
        return true;
    }
    bool read(uint32_t lba, uint8_t* out, uint32_t count = 1) {
        for (uint32_t i = 0; i < count; i++) {
            f.seekg((std::streamoff)(lba + i) * sectorSize + dataOffset);
            f.read((char*)out + 2048 * i, 2048);
            if (!f) return false;
        }
        return true;
    }
};

struct Entry {
    std::string name;
    uint32_t lba, size;
    bool dir;
};

// Joliet (UCS-2 big-endian names) is used when the disc has it: the plain ISO 9660 names on this disc are
// cut to 8.3 (SPEECHRE.TRL for SpeechRec.trl).
bool g_joliet = false;

std::vector<Entry> readDir(Disc& d, uint32_t lba, uint32_t size) {
    std::vector<Entry> out;
    std::vector<uint8_t> buf(((size + 2047) / 2048) * 2048);
    if (!d.read(lba, buf.data(), (uint32_t)buf.size() / 2048)) return out;
    size_t p = 0;
    while (p < size) {
        uint8_t len = buf[p];
        if (len == 0) { p = (p / 2048 + 1) * 2048; continue; }
        Entry e;
        memcpy(&e.lba, &buf[p + 2], 4);
        memcpy(&e.size, &buf[p + 10], 4);
        e.dir = buf[p + 25] & 2;
        uint8_t nl = buf[p + 32];
        if (g_joliet && !(nl == 1 && buf[p + 33] <= 1)) {
            for (uint8_t k = 0; k + 1 < nl; k += 2) {
                uint16_t ch = (uint16_t)(buf[p + 33 + k] << 8 | buf[p + 34 + k]);
                e.name += ch < 0x80 ? (char)ch : '_';
            }
        } else
            e.name.assign((const char*)&buf[p + 33], nl);
        size_t semi = e.name.find(';');
        if (semi != std::string::npos) e.name = e.name.substr(0, semi);
        if (!e.name.empty() && e.name.back() == '.') e.name.pop_back();
        for (auto& c : e.name) c = (char)toupper((unsigned char)c);
        if (!(nl == 1 && (buf[p + 33] == 0 || buf[p + 33] == 1))) out.push_back(e);
        p += len;
    }
    return out;
}



// Reads a whole file from the disc into memory.
bool readWhole(Disc& d, const Entry& e, std::vector<uint8_t>& out) {
    out.resize(((size_t)e.size + 2047) / 2048 * 2048);
    if (!d.read(e.lba, out.data(), (uint32_t)(out.size() / 2048))) return false;
    out.resize(e.size);
    return true;
}

bool writeFile(const fs::path& p, const std::vector<uint8_t>& d, std::string& error) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    fs::path tmp = p;
    tmp += ".part";
    {
        std::ofstream o(tmp, std::ios::binary | std::ios::trunc);
        if (!o) { error = "Could not write " + p.string(); return false; }
        o.write((const char*)d.data(), (std::streamsize)d.size());
        if (!o) { error = "Could not write " + p.string() + " (is the disk full?)"; return false; }
    }
    fs::rename(tmp, p, ec);
    if (ec) { error = "Could not write " + p.string(); return false; }
    return true;
}

// Copies one file from the disc (resumable: a complete copy is kept).
bool copyFile(Disc& d, const Entry& e, const fs::path& out, uint64_t& done, uint64_t total,
              const std::function<void(float)>& progress, std::string& error) {
    std::error_code ec;
    fs::create_directories(out.parent_path(), ec);
    if (fs::file_size(out, ec) == e.size && !ec) { done += e.size; return true; }
    fs::path tmp = out;
    tmp += ".part";
    std::ofstream o(tmp, std::ios::binary | std::ios::trunc);
    if (!o) { error = "Could not write " + tmp.string(); return false; }
    std::vector<uint8_t> buf(2048 * 64);
    uint32_t remain = e.size, lba = e.lba;
    while (remain) {
        uint32_t secs = std::min<uint32_t>(64, (remain + 2047) / 2048);
        if (!d.read(lba, buf.data(), secs)) { error = "Read error in the CD image (it may be incomplete)."; return false; }
        uint32_t n = std::min<uint32_t>(remain, secs * 2048);
        o.write((const char*)buf.data(), n);
        if (!o) { error = "Could not write " + out.string() + " (is the disk full?)"; return false; }
        remain -= n;
        lba += secs;
        done += n;
        if (progress && total) progress((float)done / (float)total);
    }
    o.close();
    fs::rename(tmp, out, ec);
    if (ec) { error = "Could not write " + out.string(); return false; }
    return true;
}

}  // namespace

// What the port installs, laid out like The Learning Company's setup ("typical" install):
//   C:\TLC\RRK          RRK32.EXE, MFC42.DLL and MainMenu.trl (the activity-choice screens; the game looks for
//                       it in its own folder) from the CD's TYPHOON folder
//   C:\WINDOWS          RRK32.INI (MFC programs keep their settings in <exe>.INI in the Windows folder), with
//                       speech recognition switched off (Microsoft SAPI 4 isn't available) and the CD: and HD:
//                       placeholders filled in, as setup does
//   CD (drive D:, label RRK20)
//                       LIBS\*.trl (all other pictures, animation and sound, 238 MB)
// The CD's RESOURCE folder (the older 16-bit edition of the game), demos and extras aren't copied.
static const uint64_t kExeSize = 707584;

static fs::path installDir(const std::string& dataDir) { return fs::path(dataDir) / "C" / "TLC" / "RRK"; }

bool cdImported(const std::string& dataDir) {
    std::error_code ec;
    fs::path inst = installDir(dataDir);
    return fs::file_size(inst / "RRK32.EXE", ec) == kExeSize && fs::exists(inst / "MFC42.DLL", ec) && fs::exists(fs::path(dataDir) / "C" / "WINDOWS" / "RRK32.INI", ec) &&
           fs::exists(inst / "MAINMENU.TRL", ec) && fs::exists(fs::path(dataDir) / "CD" / "LIBS" / "COMMON.TRL", ec) && fs::exists(fs::path(dataDir) / "CD" / ".imported", ec);
}

bool importCD(const std::string& imagePath, const std::string& dataDir, std::function<void(float)> progress,
              std::string& error) {
    Disc d;
    if (!d.open(imagePath, error)) return false;
    uint8_t pvd[2048];
    if (!d.read(16, pvd) || memcmp(pvd + 1, "CD001", 5) != 0) {
        error = "This doesn't look like a CD image (no ISO 9660 file system found).";
        return false;
    }
    Entry root{"", 0, 0, true};
    memcpy(&root.lba, pvd + 156 + 2, 4);
    memcpy(&root.size, pvd + 156 + 10, 4);
    g_joliet = false;
    for (uint32_t s = 17; s < 32; s++) {  // a Joliet supplementary volume descriptor replaces the root
        uint8_t vd[2048];
        if (!d.read(s, vd) || memcmp(vd + 1, "CD001", 5) != 0 || vd[0] == 255) break;
        if (vd[0] == 2 && vd[88] == '%' && vd[89] == '/' && (vd[90] == '@' || vd[90] == 'C' || vd[90] == 'E')) {
            memcpy(&root.lba, vd + 156 + 2, 4);
            memcpy(&root.size, vd + 156 + 10, 4);
            g_joliet = true;
            break;
        }
    }
    auto top = readDir(d, root.lba, root.size);
    auto find = [](const std::vector<Entry>& v, const char* n, bool dir) -> const Entry* {
        for (auto& e : v) if (e.dir == dir && e.name == n) return &e;
        return nullptr;
    };
    const Entry *typhoon = find(top, "TYPHOON", true), *libs = find(top, "LIBS", true);
    std::vector<Entry> tyFiles, libFiles;
    if (typhoon) tyFiles = readDir(d, typhoon->lba, typhoon->size);
    if (libs) libFiles = readDir(d, libs->lba, libs->size);
    const Entry *exe = find(tyFiles, "RRK32.EXE", false), *mfc = find(tyFiles, "MFC42.DLL", false),
                *ini = find(tyFiles, "RRK32.INI", false), *menu = find(tyFiles, "MAINMENU.TRL", false),
                *common = find(libFiles, "COMMON.TRL", false);
    if (!exe || !mfc || !ini || !menu || !common) {
        error = "This CD image doesn't contain Reader Rabbit's Kindergarten 2.0 (TYPHOON\\RRK32.EXE and LIBS\\*.TRL "
                "weren't found).";
        return false;
    }
    if (exe->size != kExeSize) {
        error = "This CD image has a different version of Reader Rabbit's Kindergarten than the one this port supports "
                "(TYPHOON\\RRK32.EXE should be 707,584 bytes).";
        return false;
    }
    std::error_code ec;
    fs::path inst = installDir(dataDir), cd = fs::path(dataDir) / "CD";
    fs::create_directories(inst, ec);
    uint64_t total = (uint64_t)exe->size + mfc->size + ini->size + menu->size, done = 0;
    for (auto& f : libFiles) if (!f.dir) total += f.size;
    if (!copyFile(d, *exe, inst / "RRK32.EXE", done, total, progress, error)) return false;
    if (!copyFile(d, *mfc, inst / "MFC42.DLL", done, total, progress, error)) return false;
    // the INI as setup writes it, with speech recognition off
    std::vector<uint8_t> iniData;
    if (!readWhole(d, *ini, iniData)) { error = "Read error in the CD image (it may be incomplete)."; return false; }
    std::string text(iniData.begin(), iniData.end()), out;
    {
        size_t pos = 0;
        while (pos < text.size()) {
            size_t e = text.find('\n', pos);
            std::string line = text.substr(pos, e == std::string::npos ? std::string::npos : e - pos);
            pos = e == std::string::npos ? text.size() : e + 1;
            if (!line.empty() && line.back() == '\r') line.pop_back();
            std::string key = line.substr(0, line.find('='));
            while (!key.empty() && key.back() == ' ') key.pop_back();
            if (key == "Enabled") line = "Enabled = 0";
            // setup fills in the CD: and HD: placeholders with the CD drive and the install folder
            for (size_t p; (p = line.find("CD:\\")) != std::string::npos;) line.replace(p, 4, "D:\\");
            for (size_t p; (p = line.find("HD:\\")) != std::string::npos;) line.replace(p, 4, "C:\\TLC\\RRK\\");
            out += line + "\r\n";
        }
    }
    done += ini->size;
    fs::create_directories(fs::path(dataDir) / "C" / "WINDOWS", ec);
    // the players and their progress are kept in this INI too: a re-import keeps an existing one
    if (fs::exists(fs::path(dataDir) / "C" / "WINDOWS" / "RRK32.INI", ec)) {}
    else if (!writeFile(fs::path(dataDir) / "C" / "WINDOWS" / "RRK32.INI", std::vector<uint8_t>(out.begin(), out.end()), error)) return false;
    fs::create_directories(inst / "LIBS", ec);
    if (!copyFile(d, *menu, inst / "MAINMENU.TRL", done, total, progress, error)) return false;
    for (auto& f : libFiles) {
        if (f.dir) continue;
        if (!copyFile(d, f, cd / "LIBS" / f.name, done, total, progress, error)) return false;
    }
    std::ofstream(cd / ".imported") << "ok\n";
    if (!cdImported(dataDir)) {
        error = "The game files on this CD image are incomplete.";
        return false;
    }
    return true;
}

void prepareDrives(const std::string& dataDir) {
    std::error_code ec;
    fs::create_directories(fs::path(dataDir) / "C" / "WINDOWS" / "TEMP", ec);
    fs::create_directories(fs::path(dataDir) / "C" / "WINDOWS" / "SYSTEM", ec);
    fs::create_directories(fs::path(dataDir) / "C" / "TLC" / "RRK" / "LIBS", ec);
}

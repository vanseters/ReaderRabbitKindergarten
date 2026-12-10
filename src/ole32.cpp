// OLE32.DLL: the game keeps all its pictures, animation and sound in OLE structured-storage files (the
// .trl "resource libraries", compound files with one storage per resource). This is a read-only compound
// file reader behind native IStorage / IStream / IEnumSTATSTG objects, plus IMalloc and the COM start-up
// calls. CoCreateInstance fails for everything: the only COM class the game asks for is the Microsoft
// Speech API's speech recognizer, which is switched off.
#include <algorithm>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <vector>

#include "emu.h"
#include "vfs.h"

namespace emu {

namespace {

// ------------------------------------------------------------------------------------------ compound file
struct DirEntry {
    std::string name;
    uint8_t type = 0;  // 1 storage, 2 stream, 5 root
    uint32_t left = 0xffffffffu, right = 0xffffffffu, child = 0xffffffffu;
    uint32_t start = 0, size = 0;
    uint8_t clsid[16] = {};
    uint64_t mtime = 0, ctime = 0;
};

struct Cfb {
    std::ifstream f;
    uint32_t secSize = 512, miniSize = 64, cutoff = 4096;
    std::vector<uint32_t> fat, minifat, miniStreamSecs;
    std::vector<DirEntry> dir;

    bool readSector(uint32_t s, uint8_t* out) {
        f.clear();
        f.seekg((std::streamoff)(s + 1) * secSize);
        f.read((char*)out, secSize);
        return (uint32_t)f.gcount() == secSize;
    }
    std::vector<uint32_t> chain(const std::vector<uint32_t>& table, uint32_t start) const {
        std::vector<uint32_t> v;
        for (uint32_t s = start; s < table.size() && v.size() <= table.size(); s = table[s]) v.push_back(s);
        return v;
    }
    bool open(const std::string& host) {
        f.open(host, std::ios::binary);
        if (!f) return false;
        uint8_t h[512];
        f.read((char*)h, 512);
        if (f.gcount() != 512 || memcmp(h, "\xd0\xcf\x11\xe0\xa1\xb1\x1a\xe1", 8) != 0) return false;
        auto r16 = [&](int o) { return (uint32_t)(h[o] | h[o + 1] << 8); };
        auto r32 = [&](int o) { return r16(o) | r16(o + 2) << 16; };
        secSize = 1u << r16(0x1e);
        miniSize = 1u << r16(0x20);
        cutoff = r32(0x38);
        if (secSize < 128 || secSize > 4096) return false;
        uint32_t nFat = r32(0x2c), dirStart = r32(0x30), miniStart = r32(0x3c), difStart = r32(0x44), nDif = r32(0x48);
        std::vector<uint32_t> fatSecs;
        for (int i = 0; i < 109 && fatSecs.size() < nFat; i++) fatSecs.push_back(r32(0x4c + 4 * i));
        std::vector<uint8_t> buf(secSize);
        for (uint32_t s = difStart, k = 0; k < nDif && fatSecs.size() < nFat && s < 0xfffffffau; k++) {
            if (!readSector(s, buf.data())) return false;
            uint32_t per = secSize / 4 - 1;
            for (uint32_t i = 0; i < per && fatSecs.size() < nFat; i++) { uint32_t v; memcpy(&v, &buf[4 * i], 4); fatSecs.push_back(v); }
            memcpy(&s, &buf[4 * per], 4);
        }
        for (uint32_t s : fatSecs) {
            if (!readSector(s, buf.data())) return false;
            for (uint32_t i = 0; i < secSize / 4; i++) { uint32_t v; memcpy(&v, &buf[4 * i], 4); fat.push_back(v); }
        }
        for (uint32_t s : chain(fat, miniStart)) {
            if (!readSector(s, buf.data())) return false;
            for (uint32_t i = 0; i < secSize / 4; i++) { uint32_t v; memcpy(&v, &buf[4 * i], 4); minifat.push_back(v); }
        }
        for (uint32_t s : chain(fat, dirStart)) {
            if (!readSector(s, buf.data())) return false;
            for (uint32_t o = 0; o + 128 <= secSize; o += 128) {
                const uint8_t* e = &buf[o];
                DirEntry d;
                uint32_t nl = std::min<uint32_t>(e[0x40] | e[0x41] << 8, 64);
                for (uint32_t k = 0; k + 1 < nl && k + 1 < 64; k += 2) {
                    uint16_t ch = (uint16_t)(e[k] | e[k + 1] << 8);
                    if (!ch) break;
                    d.name += ch < 0x80 ? (char)ch : '_';
                }
                d.type = e[0x42];
                memcpy(&d.left, e + 0x44, 4);
                memcpy(&d.right, e + 0x48, 4);
                memcpy(&d.child, e + 0x4c, 4);
                memcpy(d.clsid, e + 0x50, 16);
                memcpy(&d.ctime, e + 0x64, 8);
                memcpy(&d.mtime, e + 0x6c, 8);
                memcpy(&d.start, e + 0x74, 4);
                memcpy(&d.size, e + 0x78, 4);
                dir.push_back(d);
            }
        }
        if (dir.empty() || dir[0].type != 5) return false;
        miniStreamSecs = chain(fat, dir[0].start);
        return true;
    }
    // the children of a storage, in directory-tree order
    void children(uint32_t node, std::vector<uint32_t>& out, int depth = 0) const {
        if (node >= dir.size() || depth > 64) return;
        children(dir[node].left, out, depth + 1);
        out.push_back(node);
        children(dir[node].right, out, depth + 1);
    }
    uint32_t find(uint32_t storage, const std::string& name) const {
        std::vector<uint32_t> kids;
        children(dir[storage].child, kids);
        std::string u = dos::upper(name);
        for (uint32_t k : kids) if (dos::upper(dir[k].name) == u) return k;
        return 0xffffffffu;
    }
    // reads stream bytes [off, off + n) into out; returns bytes read
    uint32_t read(const DirEntry& e, const std::vector<uint32_t>& secs, uint32_t off, uint8_t* out, uint32_t n) {
        if (off >= e.size) return 0;
        n = std::min(n, e.size - off);
        bool mini = e.size < cutoff;
        uint32_t ss = mini ? miniSize : secSize, done = 0;
        while (done < n) {
            uint32_t pos = off + done, idx = pos / ss, within = pos % ss;
            if (idx >= secs.size()) break;
            uint32_t take = std::min(ss - within, n - done);
            uint64_t fileOff;
            if (mini) {
                uint64_t mpos = (uint64_t)secs[idx] * miniSize + within;
                uint32_t ms = (uint32_t)(mpos / secSize);
                if (ms >= miniStreamSecs.size()) break;
                fileOff = (uint64_t)(miniStreamSecs[ms] + 1) * secSize + mpos % secSize;
            } else {
                fileOff = (uint64_t)(secs[idx] + 1) * secSize + within;
            }
            f.clear();
            f.seekg((std::streamoff)fileOff);
            f.read((char*)out + done, take);
            if ((uint32_t)f.gcount() != take) break;
            done += take;
        }
        return done;
    }
};

// ------------------------------------------------------------------------------------------ COM objects
struct ComObj {
    int refs = 1;
    std::shared_ptr<Cfb> file;
    uint32_t node = 0;           // directory entry
    std::vector<uint32_t> secs;  // stream sector chain
    uint32_t pos = 0;            // stream position
    std::vector<uint32_t> enumList;  // IEnumSTATSTG
    size_t enumNext = 0;
};
std::map<uint32_t, ComObj> g_objs;  // guest interface pointer -> object
uint32_t g_vtStorage = 0, g_vtStream = 0, g_vtEnum = 0, g_malloc = 0;

uint32_t newObj(uint32_t vtbl, ComObj o) {
    uint32_t p = alloc(16);
    mem->wd(p, vtbl);
    g_objs[p] = std::move(o);
    return p;
}

ComObj* obj(uint32_t p) {
    auto it = g_objs.find(p);
    return it == g_objs.end() ? nullptr : &it->second;
}

std::string wstr(uint32_t p) {
    std::string s;
    if (!p) return s;
    for (uint32_t i = 0; i < 1024; i++) {
        uint16_t w = mem->rw(p + 2 * i);
        if (!w) break;
        s += w < 0x80 ? (char)w : '_';
    }
    return s;
}

uint32_t coAlloc(uint32_t n) { return alloc(n ? n : 1, false); }

void fillStat(uint32_t st, const Cfb& f, uint32_t node, bool noName) {
    const DirEntry& e = f.dir[node];
    memset(mem->ptr(st), 0, 72);
    if (!noName) {
        uint32_t s = coAlloc(2 * ((uint32_t)e.name.size() + 1));
        for (size_t i = 0; i < e.name.size(); i++) mem->ww(s + 2 * (uint32_t)i, (uint8_t)e.name[i]);
        mem->ww(s + 2 * (uint32_t)e.name.size(), 0);
        mem->wd(st, s);
    }
    mem->wd(st + 4, e.type == 5 ? 1 : e.type);  // STGTY_STORAGE / STGTY_STREAM
    mem->wd(st + 8, e.type == 2 ? e.size : 0);
    memcpy(mem->ptr(st + 16), &e.mtime, 8);
    memcpy(mem->ptr(st + 24), &e.ctime, 8);
    memcpy(mem->ptr(st + 32), &e.mtime, 8);
    mem->wd(st + 40, 0x10);  // STGM_READ | STGM_SHARE_EXCLUSIVE
    memcpy(mem->ptr(st + 48), e.clsid, 16);
}

const uint32_t E_NOTIMPL = 0x80004001u, E_NOINTERFACE = 0x80004002u, STG_E_FILENOTFOUND = 0x80030002u,
               STG_E_ACCESSDENIED = 0x80030005u, STG_E_INVALIDFUNCTION = 0x80030001u;

uint32_t addRef(Call& c) {
    ComObj* o = obj(c.a(0));
    return o ? (uint32_t)++o->refs : 1;
}
uint32_t release(Call& c) {
    ComObj* o = obj(c.a(0));
    if (!o) return 0;
    if (--o->refs > 0) return (uint32_t)o->refs;
    g_objs.erase(c.a(0));
    free(c.a(0));
    return 0;
}
uint32_t queryInterface(Call& c) {
    // every caller asks for the interface it already has (IUnknown / IStorage / IStream)
    if (c.a(2)) mem->wd(c.a(2), c.a(0));
    addRef(c);
    return 0;
}

uint32_t makeVtbl(const std::string& iface, const std::vector<std::pair<std::string, std::pair<int, ApiFn>>>& methods) {
    uint32_t v = alloc(4 * (uint32_t)methods.size());
    for (size_t i = 0; i < methods.size(); i++)
        mem->wd(v + 4 * (uint32_t)i, defineThunk(iface + "::" + methods[i].first, methods[i].second.first, methods[i].second.second));
    return v;
}

uint32_t openStorageFile(const std::string& dosPath, uint32_t* out) {
    std::string host = dos::g_vfs.toHost(dosPath);
    if (host.empty() || !dos::g_vfs.exists(dosPath)) return STG_E_FILENOTFOUND;
    auto f = std::make_shared<Cfb>();
    if (!f->open(host)) return 0x800300fbu;  // STG_E_INVALIDHEADER
    ComObj o;
    o.file = f;
    o.node = 0;
    *out = newObj(g_vtStorage, std::move(o));
    return 0;
}

}  // namespace

void registerOle32() {
    const std::string O = "ole32.dll";
    auto m = [](const char* n, int argc, ApiFn fn) { return std::make_pair(std::string(n), std::make_pair(argc, std::move(fn))); };
    auto notImpl = [](Call&) -> uint32_t { return E_NOTIMPL; };
    auto denied = [](Call&) -> uint32_t { return STG_E_ACCESSDENIED; };

    g_vtStorage = makeVtbl("IStorage", {
        m("QueryInterface", 3, queryInterface), m("AddRef", 1, addRef), m("Release", 1, release),
        m("CreateStream", 6, denied),
        m("OpenStream", 6, [](Call& c) -> uint32_t {
            ComObj* o = obj(c.a(0));
            if (c.a(5)) mem->wd(c.a(5), 0);
            if (!o) return STG_E_INVALIDFUNCTION;
            uint32_t k = o->file->find(o->node, wstr(c.a(1)));
            if (k == 0xffffffffu || o->file->dir[k].type != 2) return STG_E_FILENOTFOUND;
            ComObj s;
            s.file = o->file;
            s.node = k;
            const DirEntry& e = o->file->dir[k];
            s.secs = o->file->chain(e.size < o->file->cutoff ? o->file->minifat : o->file->fat, e.start);
            mem->wd(c.a(5), newObj(g_vtStream, std::move(s)));
            return 0;
        }),
        m("CreateStorage", 6, denied),
        m("OpenStorage", 7, [](Call& c) -> uint32_t {
            ComObj* o = obj(c.a(0));
            if (c.a(6)) mem->wd(c.a(6), 0);
            if (!o) return STG_E_INVALIDFUNCTION;
            uint32_t k = o->file->find(o->node, wstr(c.a(1)));
            if (k == 0xffffffffu || o->file->dir[k].type != 1) return STG_E_FILENOTFOUND;
            ComObj s;
            s.file = o->file;
            s.node = k;
            mem->wd(c.a(6), newObj(g_vtStorage, std::move(s)));
            return 0;
        }),
        m("CopyTo", 5, notImpl), m("MoveElementTo", 5, denied), m("Commit", 2, [](Call&) -> uint32_t { return 0; }),
        m("Revert", 1, [](Call&) -> uint32_t { return 0; }),
        m("EnumElements", 5, [](Call& c) -> uint32_t {
            ComObj* o = obj(c.a(0));
            if (!o) return STG_E_INVALIDFUNCTION;
            ComObj e;
            e.file = o->file;
            e.node = o->node;
            o->file->children(o->file->dir[o->node].child, e.enumList);
            mem->wd(c.a(4), newObj(g_vtEnum, std::move(e)));
            return 0;
        }),
        m("DestroyElement", 2, denied), m("RenameElement", 3, denied), m("SetElementTimes", 5, denied),
        m("SetClass", 2, denied), m("SetStateBits", 3, denied),
        m("Stat", 3, [](Call& c) -> uint32_t {
            ComObj* o = obj(c.a(0));
            if (!o) return STG_E_INVALIDFUNCTION;
            fillStat(c.a(1), *o->file, o->node, c.a(2) & 1);
            return 0;
        }),
    });

    g_vtStream = makeVtbl("IStream", {
        m("QueryInterface", 3, queryInterface), m("AddRef", 1, addRef), m("Release", 1, release),
        m("Read", 4, [](Call& c) -> uint32_t {
            ComObj* o = obj(c.a(0));
            if (!o) return STG_E_INVALIDFUNCTION;
            uint32_t n = c.a(2), got = 0;
            if (n && mem->valid(c.a(1), n)) got = o->file->read(o->file->dir[o->node], o->secs, o->pos, mem->ptr(c.a(1)), n);
            o->pos += got;
            if (c.a(3)) mem->wd(c.a(3), got);
            return got < n ? 1 : 0;  // S_FALSE at the end
        }),
        m("Write", 4, denied),
        m("Seek", 5, [](Call& c) -> uint32_t {
            ComObj* o = obj(c.a(0));
            if (!o) return STG_E_INVALIDFUNCTION;
            int64_t move = (int64_t)((uint64_t)c.a(1) | (uint64_t)c.a(2) << 32), base = 0;
            uint32_t origin = c.a(3);
            if (origin == 1) base = o->pos;
            else if (origin == 2) base = o->file->dir[o->node].size;
            int64_t np = base + move;
            if (np < 0) return STG_E_INVALIDFUNCTION;
            o->pos = (uint32_t)np;
            if (c.a(4)) { mem->wd(c.a(4), o->pos); mem->wd(c.a(4) + 4, 0); }
            return 0;
        }),
        m("SetSize", 3, denied), m("CopyTo", 6, notImpl), m("Commit", 2, [](Call&) -> uint32_t { return 0; }),
        m("Revert", 1, [](Call&) -> uint32_t { return 0; }), m("LockRegion", 6, notImpl), m("UnlockRegion", 6, notImpl),
        m("Stat", 3, [](Call& c) -> uint32_t {
            ComObj* o = obj(c.a(0));
            if (!o) return STG_E_INVALIDFUNCTION;
            fillStat(c.a(1), *o->file, o->node, c.a(2) & 1);
            return 0;
        }),
        m("Clone", 2, [](Call& c) -> uint32_t {
            ComObj* o = obj(c.a(0));
            if (!o) return STG_E_INVALIDFUNCTION;
            ComObj s = *o;
            s.refs = 1;
            mem->wd(c.a(1), newObj(g_vtStream, std::move(s)));
            return 0;
        }),
    });

    g_vtEnum = makeVtbl("IEnumSTATSTG", {
        m("QueryInterface", 3, queryInterface), m("AddRef", 1, addRef), m("Release", 1, release),
        m("Next", 4, [](Call& c) -> uint32_t {
            ComObj* o = obj(c.a(0));
            uint32_t n = 0;
            while (o && n < c.a(1) && o->enumNext < o->enumList.size()) {
                fillStat(c.a(2) + 72 * n, *o->file, o->enumList[o->enumNext++], false);
                n++;
            }
            if (c.a(3)) mem->wd(c.a(3), n);
            return n == c.a(1) ? 0 : 1;
        }),
        m("Skip", 2, [](Call& c) -> uint32_t {
            ComObj* o = obj(c.a(0));
            if (o) o->enumNext = std::min(o->enumList.size(), o->enumNext + c.a(1));
            return 0;
        }),
        m("Reset", 1, [](Call& c) -> uint32_t {
            ComObj* o = obj(c.a(0));
            if (o) o->enumNext = 0;
            return 0;
        }),
        m("Clone", 2, notImpl),
    });

    // IMalloc (CoGetMalloc / CoTaskMem*): the guest heap
    {
        uint32_t vt = makeVtbl("IMalloc", {
            m("QueryInterface", 3, queryInterface), m("AddRef", 1, [](Call&) -> uint32_t { return 2; }),
            m("Release", 1, [](Call&) -> uint32_t { return 1; }),
            m("Alloc", 2, [](Call& c) -> uint32_t { return coAlloc(c.a(1)); }),
            m("Realloc", 3, [](Call& c) -> uint32_t { return realloc(c.a(1), c.a(2)); }),
            m("Free", 2, [](Call& c) -> uint32_t { if (c.a(1)) free(c.a(1)); return 0; }),
            m("GetSize", 2, [](Call& c) -> uint32_t { return allocSize(c.a(1)); }),
            m("DidAlloc", 2, [](Call& c) -> uint32_t { return allocSize(c.a(1)) ? 1 : 0; }),
            m("HeapMinimize", 1, [](Call&) -> uint32_t { return 0; }),
        });
        g_malloc = alloc(8);
        mem->wd(g_malloc, vt);
    }

    defineApi(O, "CoInitialize", 1, [](Call&) -> uint32_t { return 0; });
    defineApi(O, "CoUninitialize", 0, [](Call&) -> uint32_t { return 0; });
    defineApi(O, "CoGetMalloc", 2, [](Call& c) -> uint32_t { mem->wd(c.a(1), g_malloc); return 0; });
    defineApi(O, "CoTaskMemAlloc", 1, [](Call& c) -> uint32_t { return coAlloc(c.a(0)); });
    defineApi(O, "CoTaskMemFree", 1, [](Call& c) -> uint32_t { if (c.a(0)) free(c.a(0)); return 0; });
    defineApi(O, "CoCreateInstance", 5, [](Call& c) -> uint32_t {
        if (c.a(4)) mem->wd(c.a(4), 0);
        return 0x80040154u;  // REGDB_E_CLASSNOTREG
    });
    defineApi(O, "StgIsStorageFile", 1, [](Call& c) -> uint32_t {
        std::string p = wstr(c.a(0));
        std::string host = dos::g_vfs.toHost(p);
        std::ifstream f(host, std::ios::binary);
        if (!f) return STG_E_FILENOTFOUND;
        char h[8] = {};
        f.read(h, 8);
        return memcmp(h, "\xd0\xcf\x11\xe0\xa1\xb1\x1a\xe1", 8) == 0 ? 0 : 1;
    });
    defineApi(O, "StgOpenStorage", 6, [](Call& c) -> uint32_t {
        if (c.a(5)) mem->wd(c.a(5), 0);
        std::string p = wstr(c.a(0));
        uint32_t stg = 0;
        uint32_t r = openStorageFile(p, &stg);
        if (g_trace || r) log("StgOpenStorage(%s, mode %x) -> %08x", p.c_str(), c.a(2), r);
        if (!r && c.a(5)) mem->wd(c.a(5), stg);
        return r;
    });
}

}  // namespace emu

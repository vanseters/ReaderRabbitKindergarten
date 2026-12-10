// DSOUND.DLL: DirectSound 3/5 secondary buffers mixed natively and played through SDL audio. The game
// creates static buffers for its sound effects and speech, and plays them once or looped; buffer memory
// lives in guest memory (Lock hands out pointers into it), so the mixer reads it from there.
#include <vector>
#include <algorithm>
#include <cmath>
#include <map>
#include <mutex>

#include "emu.h"
#include "host.h"

namespace emu {

namespace {

const uint32_t DS_OK = 0, DSERR_INVALIDPARAM = 0x80070057u, DSERR_NOINTERFACE = 0x80004002u;
const uint32_t DSBCAPS_PRIMARYBUFFER = 1;
const int kOutRate = 44100;

struct Buffer {
    int refs = 1;
    bool primary = false;
    uint32_t flags = 0;
    uint32_t data = 0, bytes = 0;  // guest memory (shared by duplicates)
    int channels = 1, bits = 8, rate = 22050, freq = 0;
    int blockAlign = 1;
    int volume = 0, pan = 0;       // hundredths of a dB
    bool playing = false, looping = false;
    double pos = 0;                // play position in frames
};

std::mutex g_mx;
std::map<uint32_t, Buffer> g_bufs;  // guest interface pointer -> buffer
uint32_t g_vtDS = 0, g_vtBuf = 0, g_ds = 0;
bool g_audio = false;
uint64_t g_lastAdvance = 0;

float gainOf(int hundredthsDb) { return hundredthsDb <= -10000 ? 0.f : std::pow(10.f, (float)hundredthsDb / 2000.f); }

float sampleAt(const Buffer& b, size_t frame, int ch) {
    uint32_t off = (uint32_t)(frame * (size_t)b.blockAlign) + (uint32_t)(ch * (b.bits / 8));
    if (off + (uint32_t)(b.bits / 8) > b.bytes) return 0.f;
    const uint8_t* p = mem->ptr(b.data + off);
    if (b.bits == 16) return (float)(int16_t)(p[0] | p[1] << 8);
    return (float)((int)p[0] - 128) * 256.f;
}

// Runs on the audio thread (or, headless, from advanceHeadless).
void mix(int16_t* out, int frames) {
    std::vector<float> acc((size_t)frames * 2, 0.f);
    {
        std::lock_guard<std::mutex> lk(g_mx);
        for (auto& kv : g_bufs) {
            Buffer& b = kv.second;
            if (b.primary || !b.playing || !b.bytes) continue;
            size_t nframes = b.bytes / (uint32_t)b.blockAlign;
            if (!nframes) continue;
            double step = (double)(b.freq ? b.freq : b.rate) / kOutRate;
            float vol = gainOf(b.volume);
            float gl = vol * (b.pan > 0 ? gainOf(-b.pan) : 1.f), gr = vol * (b.pan < 0 ? gainOf(b.pan) : 1.f);
            for (int i = 0; i < frames; i++) {
                if (b.pos >= (double)nframes) {
                    if (b.looping) b.pos = std::fmod(b.pos, (double)nframes);
                    else { b.playing = false; b.pos = 0; break; }
                }
                // linear interpolation between neighbouring frames (wrapping in looping buffers)
                size_t f0 = (size_t)b.pos, f1 = f0 + 1 < nframes ? f0 + 1 : (b.looping ? 0 : f0);
                float t = (float)(b.pos - (double)f0);
                float l = sampleAt(b, f0, 0) * (1 - t) + sampleAt(b, f1, 0) * t;
                float r = b.channels == 2 ? sampleAt(b, f0, 1) * (1 - t) + sampleAt(b, f1, 1) * t : l;
                acc[2 * (size_t)i] += l * gl;
                acc[2 * (size_t)i + 1] += r * gr;
                b.pos += step;
            }
        }
    }
    for (size_t i = 0; i < acc.size(); i++) out[i] = (int16_t)std::max(-32768.f, std::min(32767.f, acc[i]));
}

// Without an audio device (headless tests) the buffers still play out in real time.
void advanceHeadless() {
    if (g_audio) return;
    uint64_t now = nowMs();
    if (!g_lastAdvance) g_lastAdvance = now;
    int frames = (int)std::min<uint64_t>((now - g_lastAdvance) * kOutRate / 1000, kOutRate);
    if (frames <= 0) return;
    g_lastAdvance = now;
    std::vector<int16_t> scratch((size_t)frames * 2);
    mix(scratch.data(), frames);
}

Buffer* buf(uint32_t p) {
    auto it = g_bufs.find(p);
    return it == g_bufs.end() ? nullptr : &it->second;
}

uint32_t makeVtbl(const std::string& iface, const std::vector<std::pair<std::string, std::pair<int, ApiFn>>>& methods) {
    uint32_t v = alloc(4 * (uint32_t)methods.size());
    for (size_t i = 0; i < methods.size(); i++)
        mem->wd(v + 4 * (uint32_t)i, defineThunk(iface + "::" + methods[i].first, methods[i].second.first, methods[i].second.second));
    return v;
}

uint32_t newBuffer(const Buffer& b) {
    uint32_t p = alloc(16);
    mem->wd(p, g_vtBuf);
    std::lock_guard<std::mutex> lk(g_mx);
    g_bufs[p] = b;
    return p;
}

void setFormat(Buffer& b, uint32_t wfx) {
    if (!wfx) return;
    b.channels = std::max(1, std::min(2, (int)mem->rw(wfx + 2)));
    b.rate = (int)mem->rd(wfx + 4);
    b.bits = mem->rw(wfx + 14) == 16 ? 16 : 8;
    b.blockAlign = b.channels * b.bits / 8;
    if (b.rate <= 0) b.rate = 22050;
}

}  // namespace

void dsoundPump() { advanceHeadless(); }

void registerDsound() {
    auto m = [](const char* n, int argc, ApiFn fn) { return std::make_pair(std::string(n), std::make_pair(argc, std::move(fn))); };
    auto ok = [](Call&) -> uint32_t { return DS_OK; };

    g_vtBuf = makeVtbl("IDirectSoundBuffer", {
        m("QueryInterface", 3, [](Call& c) -> uint32_t { if (c.a(2)) mem->wd(c.a(2), 0); return DSERR_NOINTERFACE; }),
        m("AddRef", 1, [](Call& c) -> uint32_t {
            std::lock_guard<std::mutex> lk(g_mx);
            Buffer* b = buf(c.a(0));
            return b ? (uint32_t)++b->refs : 1;
        }),
        m("Release", 1, [](Call& c) -> uint32_t {
            std::lock_guard<std::mutex> lk(g_mx);
            Buffer* b = buf(c.a(0));
            if (!b) return 0;
            if (--b->refs > 0) return (uint32_t)b->refs;
            uint32_t data = b->data;
            g_bufs.erase(c.a(0));
            bool shared = false;
            for (auto& kv : g_bufs) if (kv.second.data == data) shared = true;
            if (data && !shared) free(data);
            free(c.a(0));
            return 0;
        }),
        m("GetCaps", 2, [](Call& c) -> uint32_t {
            Buffer* b = buf(c.a(0));
            uint32_t p = c.a(1);
            if (!b || !p) return DSERR_INVALIDPARAM;
            mem->wd(p + 4, b->flags);
            mem->wd(p + 8, b->bytes);
            mem->wd(p + 12, 0);
            mem->wd(p + 16, 0);
            return DS_OK;
        }),
        m("GetCurrentPosition", 3, [](Call& c) -> uint32_t {
            advanceHeadless();
            std::lock_guard<std::mutex> lk(g_mx);
            Buffer* b = buf(c.a(0));
            if (!b) return DSERR_INVALIDPARAM;
            uint32_t play = b->bytes ? ((uint32_t)b->pos * (uint32_t)b->blockAlign) % b->bytes : 0;
            // the write cursor runs ~15 ms ahead of the play cursor, as on real hardware
            uint32_t ahead = (uint32_t)((b->freq ? b->freq : b->rate) * 15 / 1000) * (uint32_t)b->blockAlign;
            uint32_t write = b->bytes ? (play + (b->playing ? ahead : 0)) % b->bytes : 0;
            if (c.a(1)) mem->wd(c.a(1), play);
            if (c.a(2)) mem->wd(c.a(2), write);
            return DS_OK;
        }),
        m("GetFormat", 4, [](Call& c) -> uint32_t {
            Buffer* b = buf(c.a(0));
            if (!b) return DSERR_INVALIDPARAM;
            if (c.a(3)) mem->wd(c.a(3), 18);
            if (c.a(1) && c.a(2) >= 16) {
                mem->ww(c.a(1), 1);
                mem->ww(c.a(1) + 2, (uint16_t)b->channels);
                mem->wd(c.a(1) + 4, (uint32_t)b->rate);
                mem->wd(c.a(1) + 8, (uint32_t)(b->rate * b->blockAlign));
                mem->ww(c.a(1) + 12, (uint16_t)b->blockAlign);
                mem->ww(c.a(1) + 14, (uint16_t)b->bits);
                if (c.a(2) >= 18) mem->ww(c.a(1) + 16, 0);
            }
            return DS_OK;
        }),
        m("GetVolume", 2, [](Call& c) -> uint32_t { Buffer* b = buf(c.a(0)); if (b && c.a(1)) mem->wd(c.a(1), (uint32_t)b->volume); return DS_OK; }),
        m("GetPan", 2, [](Call& c) -> uint32_t { Buffer* b = buf(c.a(0)); if (b && c.a(1)) mem->wd(c.a(1), (uint32_t)b->pan); return DS_OK; }),
        m("GetFrequency", 2, [](Call& c) -> uint32_t {
            Buffer* b = buf(c.a(0));
            if (b && c.a(1)) mem->wd(c.a(1), (uint32_t)(b->freq ? b->freq : b->rate));
            return DS_OK;
        }),
        m("GetStatus", 2, [](Call& c) -> uint32_t {
            advanceHeadless();
            std::lock_guard<std::mutex> lk(g_mx);
            Buffer* b = buf(c.a(0));
            if (!b) return DSERR_INVALIDPARAM;
            if (c.a(1)) mem->wd(c.a(1), (b->playing ? 1u : 0u) | (b->playing && b->looping ? 4u : 0u));
            return DS_OK;
        }),
        m("Initialize", 3, ok),
        m("Lock", 8, [](Call& c) -> uint32_t {
            std::lock_guard<std::mutex> lk(g_mx);
            Buffer* b = buf(c.a(0));
            if (!b || !b->bytes) return DSERR_INVALIDPARAM;
            uint32_t off = c.a(1), n = c.a(2);
            if (c.a(7) & 1) {  // DSBLOCK_FROMWRITECURSOR
                off = ((uint32_t)b->pos * (uint32_t)b->blockAlign) % b->bytes;
            }
            if (c.a(7) & 2) { off = 0; n = b->bytes; }  // DSBLOCK_ENTIREBUFFER
            off %= b->bytes;
            n = std::min(n, b->bytes);
            uint32_t n1 = std::min(n, b->bytes - off), n2 = n - n1;
            if (c.a(3)) mem->wd(c.a(3), b->data + off);
            if (c.a(4)) mem->wd(c.a(4), n1);
            if (c.a(5)) mem->wd(c.a(5), n2 ? b->data : 0);
            if (c.a(6)) mem->wd(c.a(6), n2);
            return DS_OK;
        }),
        m("Play", 4, [](Call& c) -> uint32_t {
            advanceHeadless();
            std::lock_guard<std::mutex> lk(g_mx);
            Buffer* b = buf(c.a(0));
            if (!b) return DSERR_INVALIDPARAM;
            b->playing = true;
            b->looping = c.a(3) & 1;  // DSBPLAY_LOOPING
            return DS_OK;
        }),
        m("SetCurrentPosition", 2, [](Call& c) -> uint32_t {
            std::lock_guard<std::mutex> lk(g_mx);
            Buffer* b = buf(c.a(0));
            if (!b) return DSERR_INVALIDPARAM;
            b->pos = (double)(c.a(1) / (uint32_t)b->blockAlign);
            return DS_OK;
        }),
        m("SetFormat", 2, [](Call& c) -> uint32_t {
            std::lock_guard<std::mutex> lk(g_mx);
            Buffer* b = buf(c.a(0));
            if (b && b->primary) setFormat(*b, c.a(1));
            return DS_OK;
        }),
        m("SetVolume", 2, [](Call& c) -> uint32_t {
            std::lock_guard<std::mutex> lk(g_mx);
            Buffer* b = buf(c.a(0));
            if (b) b->volume = std::max(-10000, std::min(0, (int)(int32_t)c.a(1)));
            return DS_OK;
        }),
        m("SetPan", 2, [](Call& c) -> uint32_t {
            std::lock_guard<std::mutex> lk(g_mx);
            Buffer* b = buf(c.a(0));
            if (b) b->pan = std::max(-10000, std::min(10000, (int)(int32_t)c.a(1)));
            return DS_OK;
        }),
        m("SetFrequency", 2, [](Call& c) -> uint32_t {
            std::lock_guard<std::mutex> lk(g_mx);
            Buffer* b = buf(c.a(0));
            if (b) b->freq = (int)c.a(1);
            return DS_OK;
        }),
        m("Stop", 1, [](Call& c) -> uint32_t {
            advanceHeadless();
            std::lock_guard<std::mutex> lk(g_mx);
            Buffer* b = buf(c.a(0));
            if (b) b->playing = false;
            return DS_OK;
        }),
        m("Unlock", 5, ok),
        m("Restore", 1, ok),
    });

    g_vtDS = makeVtbl("IDirectSound", {
        m("QueryInterface", 3, [](Call& c) -> uint32_t { if (c.a(2)) mem->wd(c.a(2), 0); return DSERR_NOINTERFACE; }),
        m("AddRef", 1, [](Call&) -> uint32_t { return 2; }),
        m("Release", 1, [](Call&) -> uint32_t { return 1; }),
        m("CreateSoundBuffer", 4, [](Call& c) -> uint32_t {
            uint32_t d = c.a(1);
            if (!d || !c.a(2)) return DSERR_INVALIDPARAM;
            Buffer b;
            b.flags = mem->rd(d + 4);
            b.primary = b.flags & DSBCAPS_PRIMARYBUFFER;
            if (!b.primary) {
                b.bytes = mem->rd(d + 8);
                setFormat(b, mem->rd(d + 16));
                if (b.bytes) b.data = alloc(b.bytes, true);
                if (b.bits == 8 && b.data) memset(mem->ptr(b.data), 0x80, b.bytes);
            } else {
                b.channels = 2;
                b.bits = 16;
                b.rate = kOutRate;
                b.blockAlign = 4;
            }
            mem->wd(c.a(2), newBuffer(b));
            return DS_OK;
        }),
        m("GetCaps", 2, [](Call& c) -> uint32_t {
            uint32_t p = c.a(1);
            if (!p) return DSERR_INVALIDPARAM;
            memset(mem->ptr(p + 4), 0, 92);
            mem->wd(p + 4, 0x0f1f);  // PRIMARY/SECONDARY MONO|STEREO|8BIT|16BIT, CONTINUOUSRATE
            mem->wd(p + 8, 100);
            mem->wd(p + 12, 100000);
            mem->wd(p + 20, 64);     // hardware mixing buffers
            return DS_OK;
        }),
        m("DuplicateSoundBuffer", 3, [](Call& c) -> uint32_t {
            Buffer* b = buf(c.a(1));
            if (!b || !c.a(2)) return DSERR_INVALIDPARAM;
            Buffer d = *b;
            d.refs = 1;
            d.playing = false;
            d.pos = 0;
            mem->wd(c.a(2), newBuffer(d));
            return DS_OK;
        }),
        m("SetCooperativeLevel", 3, ok),
        m("Compact", 1, ok),
        m("GetSpeakerConfig", 2, [](Call& c) -> uint32_t { if (c.a(1)) mem->wd(c.a(1), 4); return DS_OK; }),
        m("SetSpeakerConfig", 2, ok),
        m("Initialize", 2, ok),
    });

    defineApi("dsound.dll", "DirectSoundCreate", 3, [](Call& c) -> uint32_t {
        if (!g_ds) {
            g_ds = alloc(16);
            mem->wd(g_ds, g_vtDS);
            g_audio = host::audioStart(kOutRate, mix);
            log("DirectSoundCreate: audio %s", g_audio ? "started" : "not available (buffers play silently)");
        }
        if (c.a(1)) mem->wd(c.a(1), g_ds);
        return DS_OK;
    });
}

}  // namespace emu

// DirectSound 8 for F.E.A.R. 1's SndDrv.dll (LithTech's sound driver), mixed in software on SDL3.
//
// SndDrv creates the device through EAX.DLL's EAXDirectSoundCreate8 (ordinal 6) and then uses plain DirectSound:
// static and streaming secondary buffers (Lock/Unlock into guest memory), DuplicateSoundBuffer for sound
// instances, IDirectSound3DBuffer/Listener for positioning and IDirectSoundNotify for the streaming thread. EAX
// property sets (IKsPropertySet) are refused, so the driver falls back to plain DirectSound.
//
// Sound data stays in guest memory (Lock returns guest pointers). The SDL audio callback reads it directly,
// mixes every playing buffer to float stereo and signals notification events as the play cursor passes them.
#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "../guest_com.h"

using namespace shim;

namespace {

constexpr uint32_t DS_OK = 0, DSERR_INVALIDPARAM = 0x80070057, E_NOINTERFACE_ = 0x80004002,
                   DSERR_UNSUPPORTED = 0x80004001, DSERR_ALLOCATED = 0x8878000A;
constexpr uint32_t DSBCAPS_PRIMARYBUFFER = 0x1, DSBCAPS_CTRL3D = 0x10, DSBCAPS_CTRLPOSITIONNOTIFY = 0x100;
constexpr uint32_t DSBPLAY_LOOPING = 1;
constexpr uint32_t DSBSTATUS_PLAYING = 1, DSBSTATUS_LOOPING = 4;
constexpr uint32_t DSBLOCK_FROMWRITECURSOR = 1, DSBLOCK_ENTIREBUFFER = 2;
constexpr uint32_t DSBPN_OFFSETSTOP = 0xFFFFFFFF;
constexpr uint32_t DS3DMODE_HEADRELATIVE = 1, DS3DMODE_DISABLE = 2;

// First dword of each interface GUID the driver asks for.
constexpr uint32_t IID_DSBuffer = 0x279AFA85, IID_DSBuffer8 = 0x6825A449, IID_DS3DBuffer = 0x279AFA86,
                   IID_DS3DListener = 0x279AFA84, IID_DSNotify = 0xB0210783, IID_Unknown = 0x00000000,
                   IID_DS = 0x279AFA83, IID_DS8 = 0xC50A7E93;

struct Vec { float x = 0, y = 0, z = 0; };
Vec rdvec(uint32_t p) { return {rdf32(p), rdf32(p + 4), rdf32(p + 8)}; }
void wrvec(uint32_t p, const Vec& v) { wrf32(p, v.x); wrf32(p + 4, v.y); wrf32(p + 8, v.z); }
Vec sub(Vec a, Vec b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
float dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec cross(Vec a, Vec b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
float len(Vec a) { return std::sqrt(dot(a, a)); }

struct Data {  // sample storage shared by duplicated buffers
    uint32_t guest = 0, bytes = 0;
};

struct Buffer {
    uint32_t obj = 0, obj3d = 0, objNotify = 0;  // guest interface objects
    std::shared_ptr<Data> data;
    uint32_t flags = 0;
    uint16_t channels = 2, bits = 16;
    uint32_t rate = 22050, baseRate = 22050, align = 4;
    bool primary = false;
    // mixer state (under g_mu)
    bool playing = false, looping = false;
    double cursor = 0;  // in frames
    int32_t volume = 0, pan = 0;
    // 3D
    Vec pos, vel;
    float minDist = 1, maxDist = 1e9f;
    uint32_t mode = 0;
    std::vector<std::pair<uint32_t, uint32_t>> notify;  // (offset, event)
    uint32_t refs = 1;
};

struct Listener {
    Vec pos, front{0, 0, 1}, top{0, 1, 0};
    float rolloff = 1, distanceFactor = 1;
};

std::mutex g_mu;
std::unordered_map<uint32_t, std::shared_ptr<Buffer>> g_buffers;  // by any of the buffer's guest objects
Listener g_listener;
uint32_t g_listener_obj = 0;
SDL_AudioStream* g_stream = nullptr;
int g_rate = 48000;
std::vector<float> g_mix;

std::shared_ptr<Buffer> find(uint32_t obj) {
    auto it = g_buffers.find(obj);
    return it == g_buffers.end() ? nullptr : it->second;
}

float db(int32_t hundredths) { return hundredths <= -10000 ? 0.f : std::pow(10.f, hundredths / 2000.f); }

// Equal-power gains for one buffer: volume, pan and (for 3D buffers) distance and direction.
void gains(const Buffer& b, float& l, float& r) {
    float g = db(b.volume);
    float pl = b.pan > 0 ? db(-b.pan) : 1.f, pr = b.pan < 0 ? db(b.pan) : 1.f;
    if ((b.flags & DSBCAPS_CTRL3D) && b.mode != DS3DMODE_DISABLE) {
        const Vec rel = b.mode == DS3DMODE_HEADRELATIVE ? b.pos : sub(b.pos, g_listener.pos);
        const float d = len(rel);
        if (d > b.minDist) {
            const float dd = std::min(d, b.maxDist);
            g *= b.minDist / (b.minDist + g_listener.rolloff * (dd - b.minDist));
        }
        if (d > 1e-4f) {
            Vec right = cross(g_listener.top, g_listener.front);
            if (b.mode == DS3DMODE_HEADRELATIVE) right = {1, 0, 0};
            const float rl = len(right);
            const float p = rl > 0 ? std::clamp(dot(rel, right) / (d * rl), -1.f, 1.f) : 0.f;
            const float angle = (p + 1) * 0.78539816f;  // 0..pi/2
            pl *= std::cos(angle) * 1.41421356f;
            pr *= std::sin(angle) * 1.41421356f;
            pl = std::min(pl, 1.f);
            pr = std::min(pr, 1.f);
        }
    }
    l = g * pl;
    r = g * pr;
}

float sample_at(const uint8_t* base, uint32_t frame, unsigned ch, const Buffer& b) {
    const uint8_t* p = base + size_t(frame) * b.align;
    if (b.bits == 16) {
        int16_t v;
        std::memcpy(&v, p + 2 * ch, 2);
        return v * (1.f / 32768.f);
    }
    return (int(p[ch]) - 128) * (1.f / 128.f);
}

// Mixes one buffer into out (stereo float, n frames); fires notifications. Called with g_mu held.
void mix_buffer(Buffer& b, float* out, unsigned n, std::vector<uint32_t>& events) {
    if (!b.data || !b.data->guest || b.align == 0) { b.playing = false; return; }
    const uint32_t frames = b.data->bytes / b.align;
    if (!frames) { b.playing = false; return; }
    const uint8_t* base = rt::host_ptr(b.data->guest);
    const double step = double(b.rate) / g_rate;
    float gl, gr;
    gains(b, gl, gr);
    const double start = b.cursor;
    for (unsigned i = 0; i < n; ++i) {
        uint32_t f = uint32_t(b.cursor);
        if (f >= frames) {
            if (!b.looping) { b.playing = false; break; }
            b.cursor -= frames;
            f = uint32_t(b.cursor);
            if (f >= frames) { b.cursor = 0; f = 0; }
        }
        float sl = sample_at(base, f, 0, b);
        float sr = b.channels > 1 ? sample_at(base, f, 1, b) : sl;
        out[2 * i] += sl * gl;
        out[2 * i + 1] += sr * gr;
        b.cursor += step;
    }
    if (b.notify.empty()) return;
    // Byte positions passed this callback (with wrap-around for looping buffers).
    const double total = double(frames);
    const double s = start * b.align, e = b.cursor * b.align, size = total * b.align;
    for (const auto& [offset, event] : b.notify) {
        if (offset == DSBPN_OFFSETSTOP) {
            if (!b.playing) events.push_back(event);
            continue;
        }
        const double o = offset;
        const bool passed = e >= s ? (o >= s && o < e) : (o >= s || o < e - size);
        if (passed || (b.cursor >= total && o >= s)) events.push_back(event);
    }
    if (b.cursor >= total && b.looping) b.cursor = std::fmod(b.cursor, total);
}

void SDLCALL mix_callback(void*, SDL_AudioStream* stream, int additional, int) {
    if (additional <= 0) return;
    const unsigned n = unsigned(additional) / 8;
    g_mix.assign(size_t(n) * 2, 0.f);
    std::vector<uint32_t> events;
    {
        std::lock_guard lock(g_mu);
        std::vector<Buffer*> seen;
        for (auto& [obj, b] : g_buffers) {
            if (obj != b->obj || !b->playing || b->primary) continue;
            mix_buffer(*b, g_mix.data(), n, events);
        }
    }
    for (float& v : g_mix) v = std::clamp(v, -1.f, 1.f);
    SDL_PutAudioStreamData(stream, g_mix.data(), int(n * 8));
    for (uint32_t ev : events) set_event(ev);
}

bool open_output() {
    if (g_stream) return true;
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        rt::log("dsound: SDL audio unavailable: %s", SDL_GetError());
        return false;
    }
    const SDL_AudioSpec spec{SDL_AUDIO_F32, 2, 48000};
    g_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, mix_callback, nullptr);
    if (!g_stream) {
        rt::log("dsound: cannot open output: %s", SDL_GetError());
        return false;
    }
    g_rate = spec.freq;
    SDL_ResumeAudioStreamDevice(g_stream);
    rt::log("dsound: software mixer at %d Hz", g_rate);
    return true;
}

// ---- vtables (built once) ----
uint32_t g_vt_ds = 0, g_vt_buf = 0, g_vt_3d = 0, g_vt_listener = 0, g_vt_notify = 0;
void build_vtables();

uint32_t create_buffer_object(const std::shared_ptr<Buffer>& b) {
    build_vtables();
    b->obj = new_object(g_vt_buf, 8);
    b->obj3d = new_object(g_vt_3d, 8);
    b->objNotify = new_object(g_vt_notify, 8);
    g_buffers[b->obj] = b;
    g_buffers[b->obj3d] = b;
    g_buffers[b->objNotify] = b;
    return b->obj;
}

uint32_t release_buffer(uint32_t obj) {
    std::lock_guard lock(g_mu);
    auto b = find(obj);
    if (!b) return 0;
    if (--b->refs) return b->refs;
    b->playing = false;
    g_buffers.erase(b->obj);
    g_buffers.erase(b->obj3d);
    g_buffers.erase(b->objNotify);
    if (b->data && b->data.use_count() == 1 && b->data->guest) rt::heap_free(b->data->guest);
    return 0;
}

uint32_t buffer_qi(uint32_t obj, uint32_t iid, uint32_t out) {
    std::lock_guard lock(g_mu);
    auto b = find(obj);
    if (!b || !out) return DSERR_INVALIDPARAM;
    const uint32_t id = rd32(iid);
    uint32_t r = 0;
    if (id == IID_DSBuffer || id == IID_DSBuffer8 || id == IID_Unknown) r = b->obj;
    else if (id == IID_DS3DBuffer && (b->flags & DSBCAPS_CTRL3D) && !b->primary) r = b->obj3d;
    else if (id == IID_DS3DListener && b->primary) r = g_listener_obj;
    else if (id == IID_DSNotify && (b->flags & DSBCAPS_CTRLPOSITIONNOTIFY)) r = b->objNotify;
    if (!r) {
        wr32(out, 0);
        return E_NOINTERFACE_;
    }
    if (r != g_listener_obj) ++b->refs;
    wr32(out, r);
    return DS_OK;
}

// ---- IDirectSound8 ----
uint32_t ds_qi(X86*, const Args& a) {
    const uint32_t id = rd32(a[1]);
    if (id == IID_DS || id == IID_DS8 || id == IID_Unknown) {
        wr32(a[2], a[0]);
        return DS_OK;
    }
    wr32(a[2], 0);
    return E_NOINTERFACE_;
}
uint32_t ds_create_buffer(X86*, const Args& a) {  // (desc, out, outer)
    const uint32_t desc = a[1];
    if (!desc || !a[2]) return DSERR_INVALIDPARAM;
    auto b = std::make_shared<Buffer>();
    b->flags = rd32(desc + 4);
    const uint32_t bytes = rd32(desc + 8), fmt = rd32(desc + 16);
    b->primary = (b->flags & DSBCAPS_PRIMARYBUFFER) != 0;
    if (fmt) {
        b->channels = rd16(fmt + 2);
        b->rate = b->baseRate = rd32(fmt + 4);
        b->align = rd16(fmt + 12);
        b->bits = rd16(fmt + 14);
    }
    b->data = std::make_shared<Data>();
    if (!b->primary) {
        if (rd16(fmt) != 1 || (b->bits != 8 && b->bits != 16) || !b->channels || b->channels > 2) {
            rt::log("dsound: unsupported buffer format tag %u, %u ch, %u bits", rd16(fmt), b->channels, b->bits);
            return DSERR_INVALIDPARAM;
        }
        b->data->bytes = bytes;
        b->data->guest = rt::heap_alloc(bytes ? bytes : 4, true);
    }
    std::lock_guard lock(g_mu);
    wr32(a[2], create_buffer_object(b));
    return DS_OK;
}
uint32_t ds_get_caps(X86*, const Args& a) {
    if (a[1]) {
        const uint32_t size = rd32(a[1]);
        std::memset(rt::host_ptr(a[1] + 4), 0, size > 4 ? size - 4 : 0);
        wr32(a[1] + 4, 0x0F00 | 0x1F);  // DSCAPS_* (continuous rate, 8/16 bit, mono/stereo, emulated off)
        wr32(a[1] + 8, 100);            // min secondary rate
        wr32(a[1] + 12, 200000);        // max secondary rate
        wr32(a[1] + 16, 1);             // primary buffers
        wr32(a[1] + 20, 256);           // max hw mixing buffers
        wr32(a[1] + 24, 256);
        wr32(a[1] + 28, 256);
        wr32(a[1] + 32, 256);           // max hw 3D buffers
        wr32(a[1] + 36, 256);
        wr32(a[1] + 40, 256);
    }
    return DS_OK;
}
uint32_t ds_duplicate(X86*, const Args& a) {  // (original, out)
    std::lock_guard lock(g_mu);
    auto src = find(a[1]);
    if (!src || !a[2]) return DSERR_INVALIDPARAM;
    auto b = std::make_shared<Buffer>(*src);
    b->playing = false;
    b->cursor = 0;
    b->refs = 1;
    b->notify.clear();
    wr32(a[2], create_buffer_object(b));
    return DS_OK;
}
uint32_t ds_ok(X86*, const Args&) { return DS_OK; }
uint32_t ds_speaker(X86*, const Args& a) {
    if (a[1]) wr32(a[1], 4);  // DSSPEAKER_STEREO
    return DS_OK;
}

// ---- IDirectSoundBuffer8 ----
uint32_t b_qi(X86*, const Args& a) { return buffer_qi(a[0], a[1], a[2]); }
uint32_t b_addref(X86*, const Args& a) {
    std::lock_guard lock(g_mu);
    auto b = find(a[0]);
    return b ? ++b->refs : 0;
}
uint32_t b_release(X86*, const Args& a) { return release_buffer(a[0]); }
uint32_t b_get_caps(X86*, const Args& a) {
    std::lock_guard lock(g_mu);
    auto b = find(a[0]);
    if (!b || !a[1]) return DSERR_INVALIDPARAM;
    wr32(a[1] + 4, b->flags);
    wr32(a[1] + 8, b->data ? b->data->bytes : 0);
    wr32(a[1] + 12, 0);
    wr32(a[1] + 16, 0);
    return DS_OK;
}
uint32_t b_get_position(X86*, const Args& a) {  // (play, write)
    std::lock_guard lock(g_mu);
    auto b = find(a[0]);
    if (!b) return DSERR_INVALIDPARAM;
    const uint32_t size = b->data ? b->data->bytes : 0;
    uint32_t play = size ? (uint32_t(b->cursor) * b->align) % size : 0;
    // Write cursor: ~15 ms ahead of the play cursor (what the next mix callback may already read).
    const uint32_t ahead = (uint32_t(b->rate * 0.015) + 1) * b->align;
    if (a[1]) wr32(a[1], play);
    if (a[2]) wr32(a[2], size ? (play + (b->playing ? ahead : 0)) % size : 0);
    return DS_OK;
}
uint32_t b_get_format(X86*, const Args& a) {  // (wfx, size, written)
    std::lock_guard lock(g_mu);
    auto b = find(a[0]);
    if (!b) return DSERR_INVALIDPARAM;
    if (a[1] && a[2] >= 16) {
        wr16(a[1], 1);
        wr16(a[1] + 2, b->channels);
        wr32(a[1] + 4, b->baseRate);
        wr32(a[1] + 8, b->baseRate * b->align);
        wr16(a[1] + 12, uint16_t(b->align));
        wr16(a[1] + 14, b->bits);
        if (a[2] >= 18) wr16(a[1] + 16, 0);
    }
    if (a[3]) wr32(a[3], 18);
    return DS_OK;
}
uint32_t b_get_volume(X86*, const Args& a) {
    std::lock_guard lock(g_mu);
    auto b = find(a[0]);
    if (b && a[1]) wr32(a[1], uint32_t(b->volume));
    return DS_OK;
}
uint32_t b_get_pan(X86*, const Args& a) {
    std::lock_guard lock(g_mu);
    auto b = find(a[0]);
    if (b && a[1]) wr32(a[1], uint32_t(b->pan));
    return DS_OK;
}
uint32_t b_get_frequency(X86*, const Args& a) {
    std::lock_guard lock(g_mu);
    auto b = find(a[0]);
    if (b && a[1]) wr32(a[1], b->rate);
    return DS_OK;
}
uint32_t b_get_status(X86*, const Args& a) {
    std::lock_guard lock(g_mu);
    auto b = find(a[0]);
    if (!b || !a[1]) return DSERR_INVALIDPARAM;
    wr32(a[1], (b->playing ? DSBSTATUS_PLAYING : 0) | (b->playing && b->looping ? DSBSTATUS_LOOPING : 0));
    return DS_OK;
}
uint32_t b_lock(X86*, const Args& a) {  // (offset, bytes, p1, n1, p2, n2, flags)
    std::lock_guard lock(g_mu);
    auto b = find(a[0]);
    if (!b || !b->data || !b->data->guest) return DSERR_INVALIDPARAM;
    const uint32_t size = b->data->bytes;
    uint32_t offset = a[1], bytes = a[2];
    if (a[7] & DSBLOCK_FROMWRITECURSOR) offset = size ? (uint32_t(b->cursor) * b->align) % size : 0;
    if (a[7] & DSBLOCK_ENTIREBUFFER) bytes = size;
    if (offset >= size || bytes > size) return DSERR_INVALIDPARAM;
    const uint32_t first = std::min(bytes, size - offset);
    if (a[3]) wr32(a[3], b->data->guest + offset);
    if (a[4]) wr32(a[4], first);
    if (a[5]) wr32(a[5], bytes > first ? b->data->guest : 0);
    if (a[6]) wr32(a[6], bytes > first ? bytes - first : 0);
    return DS_OK;
}
uint32_t b_play(X86*, const Args& a) {  // (reserved, priority, flags)
    if (!open_output()) return DS_OK;
    std::lock_guard lock(g_mu);
    auto b = find(a[0]);
    if (!b) return DSERR_INVALIDPARAM;
    if (b->primary) return DS_OK;
    b->looping = (a[3] & DSBPLAY_LOOPING) != 0;
    b->playing = true;
    return DS_OK;
}
uint32_t b_set_position(X86*, const Args& a) {
    std::lock_guard lock(g_mu);
    auto b = find(a[0]);
    if (!b || !b->align) return DSERR_INVALIDPARAM;
    b->cursor = double(a[1] / b->align);
    return DS_OK;
}
uint32_t b_set_volume(X86*, const Args& a) {
    std::lock_guard lock(g_mu);
    if (auto b = find(a[0])) b->volume = std::clamp(int32_t(a[1]), -10000, 0);
    return DS_OK;
}
uint32_t b_set_pan(X86*, const Args& a) {
    std::lock_guard lock(g_mu);
    if (auto b = find(a[0])) b->pan = std::clamp(int32_t(a[1]), -10000, 10000);
    return DS_OK;
}
uint32_t b_set_frequency(X86*, const Args& a) {
    std::lock_guard lock(g_mu);
    if (auto b = find(a[0])) b->rate = a[1] ? std::clamp<uint32_t>(a[1], 100, 200000) : b->baseRate;
    return DS_OK;
}
uint32_t b_stop(X86*, const Args& a) {
    std::vector<uint32_t> events;
    {
        std::lock_guard lock(g_mu);
        auto b = find(a[0]);
        if (!b) return DSERR_INVALIDPARAM;
        b->playing = false;
        for (const auto& [offset, event] : b->notify)
            if (offset == DSBPN_OFFSETSTOP) events.push_back(event);
    }
    for (uint32_t ev : events) set_event(ev);
    return DS_OK;
}
uint32_t b_unlock(X86*, const Args&) { return DS_OK; }
uint32_t b_unsupported(X86*, const Args&) { return DSERR_UNSUPPORTED; }

// ---- IDirectSound3DBuffer8 ----
template <typename F>
uint32_t with3d(uint32_t obj, F f) {
    std::lock_guard lock(g_mu);
    auto b = find(obj);
    if (!b) return DSERR_INVALIDPARAM;
    f(*b);
    return DS_OK;
}
uint32_t d3_get_all(X86*, const Args& a) {
    return with3d(a[0], [&](Buffer& b) {
        const uint32_t p = a[1];
        if (!p) return;
        wrvec(p + 4, b.pos);
        wrvec(p + 16, b.vel);
        wr32(p + 28, 360);
        wr32(p + 32, 360);
        wrvec(p + 36, {0, 0, 1});
        wr32(p + 48, 0);
        wrf32(p + 52, b.minDist);
        wrf32(p + 56, b.maxDist);
        wr32(p + 60, b.mode);
    });
}
uint32_t d3_set_all(X86*, const Args& a) {
    return with3d(a[0], [&](Buffer& b) {
        const uint32_t p = a[1];
        if (!p) return;
        b.pos = rdvec(p + 4);
        b.vel = rdvec(p + 16);
        b.minDist = std::max(rdf32(p + 52), 0.0001f);
        b.maxDist = std::max(rdf32(p + 56), b.minDist);
        b.mode = rd32(p + 60);
    });
}
uint32_t d3_get_max(X86*, const Args& a) { return with3d(a[0], [&](Buffer& b) { if (a[1]) wrf32(a[1], b.maxDist); }); }
uint32_t d3_get_min(X86*, const Args& a) { return with3d(a[0], [&](Buffer& b) { if (a[1]) wrf32(a[1], b.minDist); }); }
uint32_t d3_get_mode(X86*, const Args& a) { return with3d(a[0], [&](Buffer& b) { if (a[1]) wr32(a[1], b.mode); }); }
uint32_t d3_get_pos(X86*, const Args& a) { return with3d(a[0], [&](Buffer& b) { if (a[1]) wrvec(a[1], b.pos); }); }
uint32_t d3_get_vel(X86*, const Args& a) { return with3d(a[0], [&](Buffer& b) { if (a[1]) wrvec(a[1], b.vel); }); }
uint32_t d3_set_max(X86*, const Args& a) {  // (float, apply)
    return with3d(a[0], [&](Buffer& b) { uint32_t v = a[1]; float f; std::memcpy(&f, &v, 4); b.maxDist = std::max(f, b.minDist); });
}
uint32_t d3_set_min(X86*, const Args& a) {
    return with3d(a[0], [&](Buffer& b) { uint32_t v = a[1]; float f; std::memcpy(&f, &v, 4); b.minDist = std::max(f, 0.0001f); });
}
uint32_t d3_set_mode(X86*, const Args& a) { return with3d(a[0], [&](Buffer& b) { b.mode = a[1]; }); }
float argf(const Args& a, int i) { uint32_t v = a[i]; float f; std::memcpy(&f, &v, 4); return f; }
uint32_t d3_set_pos(X86*, const Args& a) {  // (x, y, z, apply)
    return with3d(a[0], [&](Buffer& b) { b.pos = {argf(a, 1), argf(a, 2), argf(a, 3)}; });
}
uint32_t d3_set_vel(X86*, const Args& a) {
    return with3d(a[0], [&](Buffer& b) { b.vel = {argf(a, 1), argf(a, 2), argf(a, 3)}; });
}
uint32_t d3_ok(X86*, const Args&) { return DS_OK; }
uint32_t d3_get_angles(X86*, const Args& a) {
    if (a[1]) wr32(a[1], 360);
    if (a[2]) wr32(a[2], 360);
    return DS_OK;
}
uint32_t d3_get_orient(X86*, const Args& a) {
    if (a[1]) wrvec(a[1], {0, 0, 1});
    return DS_OK;
}
uint32_t d3_get_outside(X86*, const Args& a) {
    if (a[1]) wr32(a[1], 0);
    return DS_OK;
}

// ---- IDirectSound3DListener8 ----
uint32_t l_get_all(X86*, const Args& a) {
    std::lock_guard lock(g_mu);
    const uint32_t p = a[1];
    if (!p) return DSERR_INVALIDPARAM;
    wrvec(p + 4, g_listener.pos);
    wrvec(p + 16, {});
    wrvec(p + 28, g_listener.front);
    wrvec(p + 40, g_listener.top);
    wrf32(p + 52, g_listener.distanceFactor);
    wrf32(p + 56, g_listener.rolloff);
    wrf32(p + 60, 1);
    return DS_OK;
}
uint32_t l_set_all(X86*, const Args& a) {
    std::lock_guard lock(g_mu);
    const uint32_t p = a[1];
    if (!p) return DSERR_INVALIDPARAM;
    g_listener.pos = rdvec(p + 4);
    g_listener.front = rdvec(p + 28);
    g_listener.top = rdvec(p + 40);
    g_listener.distanceFactor = rdf32(p + 52);
    g_listener.rolloff = rdf32(p + 56);
    return DS_OK;
}
uint32_t l_get_float(X86*, const Args& a) {
    if (a[1]) wrf32(a[1], 1);
    return DS_OK;
}
uint32_t l_get_orient(X86*, const Args& a) {
    std::lock_guard lock(g_mu);
    if (a[1]) wrvec(a[1], g_listener.front);
    if (a[2]) wrvec(a[2], g_listener.top);
    return DS_OK;
}
uint32_t l_get_pos(X86*, const Args& a) {
    std::lock_guard lock(g_mu);
    if (a[1]) wrvec(a[1], g_listener.pos);
    return DS_OK;
}
uint32_t l_get_vel(X86*, const Args& a) {
    if (a[1]) wrvec(a[1], {});
    return DS_OK;
}
uint32_t l_set_distance(X86*, const Args& a) {
    std::lock_guard lock(g_mu);
    g_listener.distanceFactor = argf(a, 1);
    return DS_OK;
}
uint32_t l_set_orient(X86*, const Args& a) {  // (fx, fy, fz, tx, ty, tz, apply)
    std::lock_guard lock(g_mu);
    g_listener.front = {argf(a, 1), argf(a, 2), argf(a, 3)};
    g_listener.top = {argf(a, 4), argf(a, 5), argf(a, 6)};
    return DS_OK;
}
uint32_t l_set_pos(X86*, const Args& a) {
    std::lock_guard lock(g_mu);
    g_listener.pos = {argf(a, 1), argf(a, 2), argf(a, 3)};
    return DS_OK;
}
uint32_t l_set_rolloff(X86*, const Args& a) {
    std::lock_guard lock(g_mu);
    g_listener.rolloff = argf(a, 1);
    return DS_OK;
}
uint32_t l_qi(X86*, const Args& a) {
    if (a[2]) wr32(a[2], a[0]);
    return DS_OK;
}
uint32_t l_ref(X86*, const Args&) { return 1; }

// ---- IDirectSoundNotify ----
uint32_t n_set_positions(X86*, const Args& a) {  // (count, DSBPOSITIONNOTIFY* {offset, event})
    std::lock_guard lock(g_mu);
    auto b = find(a[0]);
    if (!b) return DSERR_INVALIDPARAM;
    if (b->playing) return 0x88780064;  // DSERR_INVALIDCALL
    b->notify.clear();
    for (uint32_t i = 0; i < a[1]; ++i) b->notify.emplace_back(rd32(a[2] + 8 * i), rd32(a[2] + 8 * i + 4));
    return DS_OK;
}

void build_vtables() {
    if (g_vt_ds) return;
    g_vt_ds = make_vtable({
        COM_FN<2, ds_qi>, COM_FN<0, com_addref>, COM_FN<0, com_release>, COM_FN<3, ds_create_buffer>,
        COM_FN<1, ds_get_caps>, COM_FN<2, ds_duplicate>, COM_FN<2, ds_ok>, COM_FN<0, ds_ok>, COM_FN<1, ds_speaker>,
        COM_FN<1, ds_ok>, COM_FN<1, ds_ok>, COM_FN<1, ds_ok>,
    });
    g_vt_buf = make_vtable({
        COM_FN<2, b_qi>, COM_FN<0, b_addref>, COM_FN<0, b_release>, COM_FN<1, b_get_caps>, COM_FN<2, b_get_position>,
        COM_FN<3, b_get_format>, COM_FN<1, b_get_volume>, COM_FN<1, b_get_pan>, COM_FN<1, b_get_frequency>,
        COM_FN<1, b_get_status>, COM_FN<2, ds_ok>, COM_FN<7, b_lock>, COM_FN<3, b_play>, COM_FN<1, b_set_position>,
        COM_FN<1, ds_ok>, COM_FN<1, b_set_volume>, COM_FN<1, b_set_pan>, COM_FN<1, b_set_frequency>, COM_FN<0, b_stop>,
        COM_FN<4, b_unlock>, COM_FN<0, ds_ok>, COM_FN<3, b_unsupported>, COM_FN<3, b_unsupported>,
        COM_FN<4, b_unsupported>,
    });
    g_vt_3d = make_vtable({
        COM_FN<2, b_qi>, COM_FN<0, b_addref>, COM_FN<0, b_release>, COM_FN<1, d3_get_all>, COM_FN<2, d3_get_angles>,
        COM_FN<1, d3_get_orient>, COM_FN<1, d3_get_outside>, COM_FN<1, d3_get_max>, COM_FN<1, d3_get_min>,
        COM_FN<1, d3_get_mode>, COM_FN<1, d3_get_pos>, COM_FN<1, d3_get_vel>, COM_FN<2, d3_set_all>,
        COM_FN<3, d3_ok>, COM_FN<4, d3_ok>, COM_FN<2, d3_ok>, COM_FN<2, d3_set_max>, COM_FN<2, d3_set_min>,
        COM_FN<2, d3_set_mode>, COM_FN<4, d3_set_pos>, COM_FN<4, d3_set_vel>,
    });
    g_vt_listener = make_vtable({
        COM_FN<2, l_qi>, COM_FN<0, l_ref>, COM_FN<0, l_ref>, COM_FN<1, l_get_all>, COM_FN<1, l_get_float>,
        COM_FN<1, l_get_float>, COM_FN<2, l_get_orient>, COM_FN<1, l_get_pos>, COM_FN<1, l_get_float>,
        COM_FN<1, l_get_vel>, COM_FN<2, l_set_all>, COM_FN<2, l_set_distance>, COM_FN<2, d3_ok>,
        COM_FN<7, l_set_orient>, COM_FN<4, l_set_pos>, COM_FN<2, l_set_rolloff>, COM_FN<4, d3_ok>, COM_FN<0, d3_ok>,
    });
    g_vt_notify = make_vtable({COM_FN<2, b_qi>, COM_FN<0, b_addref>, COM_FN<0, b_release>, COM_FN<2, n_set_positions>});
    g_listener_obj = new_object(g_vt_listener, 0);
}

uint32_t create_device(uint32_t out) {
    if (!out) return DSERR_INVALIDPARAM;
    if (std::getenv("FEAR1_NO_SOUND")) {
        wr32(out, 0);
        return DSERR_ALLOCATED;
    }
    std::lock_guard lock(g_mu);
    build_vtables();
    wr32(out, new_object(g_vt_ds, 0));
    rt::log("dsound: DirectSound8 device created (software mixing, EAX off)");
    return DS_OK;
}

}  // namespace

// EAX.DLL ordinal 6: EAXDirectSoundCreate8(const GUID* device, IDirectSound8** out, IUnknown* outer)
STDCALL_ORD(eax, 6, 3) { return create_device(a[1]); }
STDCALL(dsound, DirectSoundCreate8, 3) { return create_device(a[1]); }
STDCALL(dsound, DirectSoundCreate, 3) { return create_device(a[1]); }

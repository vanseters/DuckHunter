// Miles Sound System (MSS32.DLL) digital sample API, mixed natively and played through SDL audio.
#include <algorithm>
#include <cmath>
#include <mutex>

#include "emu.h"
#include "host.h"
#include "user.h"

namespace emu {

enum : uint32_t { SMP_FREE = 1, SMP_DONE = 2, SMP_PLAYING = 4, SMP_STOPPED = 8 };

struct Sample {
    uint32_t handle = 0;
    uint32_t status = SMP_DONE;
    std::vector<int16_t> pcm;  // interleaved
    int channels = 1, rate = 22050, playRate = 22050, blockAlign = 2;
    double pos = 0;            // in frames
    uint32_t loopCount = 1;    // 0 = forever
    uint32_t loopsLeft = 1;
    int volume = 127;
    uint32_t eob = 0;
    bool eobPending = false;
};

static std::mutex g_mx;
static std::map<uint32_t, Sample> g_samples;
static int g_master = 127;
static int g_outRate = 44100;
static uint32_t g_driver = 0, g_lastError = 0;

// Runs on the audio thread.
static void mix(int16_t* out, int frames) {
    std::vector<float> acc((size_t)frames * 2, 0.f);
    {
        std::lock_guard<std::mutex> lk(g_mx);
        for (auto& kv : g_samples) {
            Sample& s = kv.second;
            if (s.status != SMP_PLAYING || s.pcm.empty()) continue;
            size_t nframes = s.pcm.size() / (size_t)s.channels;
            double step = (double)s.playRate / g_outRate;
            float vol = (float)s.volume / 127.f * (float)g_master / 127.f;
            for (int i = 0; i < frames; i++) {
                if (s.pos >= (double)nframes) {
                    if (s.loopCount == 0 || --s.loopsLeft > 0) s.pos -= (double)nframes;
                    else {
                        s.status = SMP_DONE;
                        s.eobPending = true;
                        break;
                    }
                }
                size_t f0 = (size_t)s.pos;
                size_t f1 = f0 + 1 < nframes ? f0 + 1 : (s.loopCount != 1 ? 0 : f0);
                float t = (float)(s.pos - (double)f0);
                float l, r;
                if (s.channels == 1) {
                    l = r = (float)s.pcm[f0] * (1 - t) + (float)s.pcm[f1] * t;
                } else {
                    l = (float)s.pcm[2 * f0] * (1 - t) + (float)s.pcm[2 * f1] * t;
                    r = (float)s.pcm[2 * f0 + 1] * (1 - t) + (float)s.pcm[2 * f1 + 1] * t;
                }
                acc[2 * (size_t)i] += l * vol;
                acc[2 * (size_t)i + 1] += r * vol;
                s.pos += step;
            }
        }
    }
    for (size_t i = 0; i < acc.size(); i++) out[i] = (int16_t)std::max(-32768.f, std::min(32767.f, acc[i]));
}

void pumpAudio() {
    std::vector<std::pair<uint32_t, uint32_t>> due;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        for (auto& kv : g_samples)
            if (kv.second.eobPending) {
                kv.second.eobPending = false;
                if (kv.second.eob) due.push_back({kv.second.eob, kv.first});
            }
    }
    for (auto& d : due) cpu->call(d.first, {d.second});
}

// Parses a RIFF WAVE image in guest memory (PCM 8/16-bit, mono/stereo).
static bool loadWave(Sample& s, uint32_t p) {
    if (mem->rd(p) != 0x46464952 || mem->rd(p + 8) != 0x45564157) return false;
    uint32_t end = p + 8 + mem->rd(p + 4), q = p + 12;
    int fmt = 0, bits = 16;
    uint32_t data = 0, dataLen = 0;
    while (q + 8 <= end) {
        uint32_t id = mem->rd(q), len = mem->rd(q + 4);
        if (id == 0x20746d66) {  // "fmt "
            fmt = mem->rw(q + 8);
            s.channels = mem->rw(q + 10);
            s.rate = (int)mem->rd(q + 12);
            s.blockAlign = mem->rw(q + 20);
            bits = mem->rw(q + 22);
        } else if (id == 0x61746164) {  // "data"
            data = q + 8;
            dataLen = len;
        }
        q += 8 + ((len + 1) & ~1u);
    }
    if (fmt != 1 || !data || (bits != 8 && bits != 16) || s.channels < 1 || s.channels > 2) {
        log("Miles: unsupported sound (format %d, %d bits)", fmt, bits);
        return false;
    }
    if (!mem->valid(data, dataLen)) dataLen = mem->size - data;
    if (bits == 8) {
        s.pcm.resize(dataLen);
        const uint8_t* b = mem->ptr(data);
        for (uint32_t i = 0; i < dataLen; i++) s.pcm[i] = (int16_t)(((int)b[i] - 128) << 8);
    } else {
        s.pcm.resize(dataLen / 2);
        memcpy(s.pcm.data(), mem->ptr(data), s.pcm.size() * 2);
    }
    s.playRate = s.rate;
    if (g_trace) log("Miles: sound at %08x: %d Hz, %d-bit, %d channel(s), %u bytes", p, s.rate, bits, s.channels, dataLen);
    return true;
}

void registerMss() {
    const std::string M = "mss32.dll";
    defineApi(M, "_AIL_startup@0", 0, [](Call&) -> uint32_t {
        host::audioStart(g_outRate, mix);
        return 1;
    });
    defineApi(M, "_AIL_shutdown@0", 0, [](Call&) -> uint32_t {
        host::audioStop();
        std::lock_guard<std::mutex> lk(g_mx);
        g_samples.clear();
        return 0;
    });
    defineApi(M, "_AIL_set_preference@8", 2, [](Call&) -> uint32_t { return 0; });
    defineApi(M, "_AIL_waveOutOpen@16", 4, [](Call& c) -> uint32_t {
        if (!g_driver) g_driver = alloc(0x100);
        if (c.a(0)) mem->wd(c.a(0), g_driver);
        if (c.a(1)) mem->wd(c.a(1), 0);
        return 0;
    });
    defineApi(M, "_AIL_last_error@0", 0, [](Call&) -> uint32_t {
        if (!g_lastError) g_lastError = allocString("");
        return g_lastError;
    });
    defineApi(M, "_AIL_ms_count@0", 0, [](Call&) -> uint32_t { return (uint32_t)nowMs(); });
    defineApi(M, "_AIL_allocate_sample_handle@4", 1, [](Call&) -> uint32_t {
        uint32_t h = alloc(0x100);
        std::lock_guard<std::mutex> lk(g_mx);
        g_samples[h].handle = h;
        return h;
    });
    defineApi(M, "_AIL_init_sample@4", 1, [](Call& c) -> uint32_t {
        std::lock_guard<std::mutex> lk(g_mx);
        auto it = g_samples.find(c.a(0));
        if (it != g_samples.end()) {
            uint32_t eob = it->second.eob;
            it->second = Sample();
            it->second.handle = c.a(0);
            it->second.eob = eob;
        }
        return 0;
    });
    defineApi(M, "_AIL_set_sample_file@12", 3, [](Call& c) -> uint32_t {
        Sample tmp;
        if (!loadWave(tmp, c.a(1))) return 0;
        std::lock_guard<std::mutex> lk(g_mx);
        auto it = g_samples.find(c.a(0));
        if (it == g_samples.end()) return 0;
        Sample& s = it->second;
        s.pcm = std::move(tmp.pcm);
        s.channels = tmp.channels;
        s.rate = s.playRate = tmp.rate;
        s.blockAlign = tmp.blockAlign;
        s.pos = 0;
        s.status = SMP_DONE;
        s.eobPending = false;
        return 1;
    });
    auto with = [](uint32_t h, const std::function<uint32_t(Sample&)>& f) -> uint32_t {
        std::lock_guard<std::mutex> lk(g_mx);
        auto it = g_samples.find(h);
        return it == g_samples.end() ? 0 : f(it->second);
    };
    defineApi(M, "_AIL_start_sample@4", 1, [with](Call& c) -> uint32_t {
        return with(c.a(0), [](Sample& s) {
            s.pos = 0;
            s.loopsLeft = s.loopCount;
            s.eobPending = false;
            s.status = SMP_PLAYING;
            return 0u;
        });
    });
    defineApi(M, "_AIL_stop_sample@4", 1, [with](Call& c) -> uint32_t {
        return with(c.a(0), [](Sample& s) { if (s.status == SMP_PLAYING) s.status = SMP_STOPPED; return 0u; });
    });
    defineApi(M, "_AIL_resume_sample@4", 1, [with](Call& c) -> uint32_t {
        return with(c.a(0), [](Sample& s) {
            if (s.status == SMP_STOPPED || (s.status == SMP_DONE && !s.pcm.empty() && s.pos == 0)) s.status = SMP_PLAYING;
            return 0u;
        });
    });
    defineApi(M, "_AIL_end_sample@4", 1, [with](Call& c) -> uint32_t {
        return with(c.a(0), [](Sample& s) { s.status = SMP_DONE; s.eobPending = false; return 0u; });
    });
    defineApi(M, "_AIL_sample_status@4", 1, [with](Call& c) -> uint32_t {
        return with(c.a(0), [](Sample& s) { return s.status; });
    });
    defineApi(M, "_AIL_sample_position@4", 1, [with](Call& c) -> uint32_t {
        return with(c.a(0), [](Sample& s) { return (uint32_t)s.pos * (uint32_t)s.blockAlign; });
    });
    defineApi(M, "_AIL_set_sample_loop_count@8", 2, [with](Call& c) -> uint32_t {
        uint32_t n = c.a(1);
        return with(c.a(0), [n](Sample& s) { s.loopCount = n; s.loopsLeft = n; return 0u; });
    });
    defineApi(M, "_AIL_set_sample_volume@8", 2, [with](Call& c) -> uint32_t {
        int v = std::max(0, std::min(127, c.i(1)));
        return with(c.a(0), [v](Sample& s) { s.volume = v; return 0u; });
    });
    defineApi(M, "_AIL_sample_volume@4", 1, [with](Call& c) -> uint32_t {
        return with(c.a(0), [](Sample& s) { return (uint32_t)s.volume; });
    });
    defineApi(M, "_AIL_set_sample_playback_rate@8", 2, [with](Call& c) -> uint32_t {
        int r = std::max(1000, std::min(200000, c.i(1)));
        return with(c.a(0), [r](Sample& s) { s.playRate = r; return 0u; });
    });
    defineApi(M, "_AIL_sample_playback_rate@4", 1, [with](Call& c) -> uint32_t {
        return with(c.a(0), [](Sample& s) { return (uint32_t)s.playRate; });
    });
    defineApi(M, "_AIL_digital_master_volume@4", 1, [](Call&) -> uint32_t { return (uint32_t)g_master; });
    defineApi(M, "_AIL_set_digital_master_volume@8", 2, [](Call& c) -> uint32_t {
        g_master = std::max(0, std::min(127, c.i(1)));
        return 0;
    });
    defineApi(M, "_AIL_register_EOB_callback@8", 2, [](Call& c) -> uint32_t {
        std::lock_guard<std::mutex> lk(g_mx);
        auto it = g_samples.find(c.a(0));
        if (it == g_samples.end()) return 0;
        uint32_t old = it->second.eob;
        it->second.eob = c.a(1);
        return old;
    });
}

}  // namespace emu

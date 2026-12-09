#include "platform/audio.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace oc {

static constexpr int kRate = 48000;
static constexpr size_t kRingFrames = kRate;  // 1 s

bool Audio::init() {
    SDL_AudioSpec want{}, have{};
    want.freq = kRate;
    want.format = AUDIO_F32SYS;
    want.channels = 2;
    want.samples = 1024;
    want.callback = callback;
    want.userdata = this;
    device_ = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
    if (!device_) {
        std::fprintf(stderr, "[audio] open: %s\n", SDL_GetError());
        return false;
    }
    ring_.assign(kRingFrames * 2, 0.0f);
    SDL_PauseAudioDevice(device_, 0);
    return true;
}

void Audio::shutdown() {
    if (device_) SDL_CloseAudioDevice(device_);
    device_ = 0;
}

bool Audio::load(const std::string& path) {
    {
        std::lock_guard lk(mu_);
        if (auto it = clips_.find(path); it != clips_.end()) return it->second != nullptr;
    }
    SDL_AudioSpec spec;
    Uint8* buf = nullptr;
    Uint32 len = 0;
    std::shared_ptr<Clip> clip;
    if (SDL_LoadWAV(path.c_str(), &spec, &buf, &len)) {
        SDL_AudioCVT cvt;
        if (SDL_BuildAudioCVT(&cvt, spec.format, spec.channels, spec.freq, AUDIO_F32SYS, 2, kRate) >= 0) {
            cvt.len = (int)len;
            std::vector<Uint8> work((size_t)len * (cvt.len_mult > 0 ? cvt.len_mult : 1));
            std::copy(buf, buf + len, work.begin());
            cvt.buf = work.data();
            if (cvt.needed == 0 || SDL_ConvertAudio(&cvt) == 0) {
                int outLen = cvt.needed ? cvt.len_cvt : (int)len;
                clip = std::make_shared<Clip>();
                auto* f = reinterpret_cast<float*>(work.data());
                clip->samples.assign(f, f + outLen / sizeof(float));
            }
        }
        SDL_FreeWAV(buf);
    }
    if (!clip) std::fprintf(stderr, "[audio] %s: %s\n", path.c_str(), SDL_GetError());
    std::lock_guard lk(mu_);
    clips_[path] = clip;
    return clip != nullptr;
}

VoiceId Audio::play(const std::string& path, float volume, float pan, float pitch, bool loop) {
    if (!device_ || !load(path)) return 0;
    std::lock_guard lk(mu_);
    Voice v{next_++, clips_[path], 0, volume, pan, pitch, loop};
    voices_.push_back(v);
    return v.id;
}

void Audio::stop(VoiceId id) {
    std::lock_guard lk(mu_);
    std::erase_if(voices_, [&](const Voice& v) { return v.id == id; });
}

void Audio::stopAll() {
    std::lock_guard lk(mu_);
    voices_.clear();
}

bool Audio::playing(VoiceId id) const {
    std::lock_guard lk(mu_);
    return std::any_of(voices_.begin(), voices_.end(), [&](const Voice& v) { return v.id == id; });
}

double Audio::position(VoiceId id) const {
    std::lock_guard lk(mu_);
    for (auto& v : voices_)
        if (v.id == id) return v.pos;
    return 0;
}

#define OC_VOICE_SET(fn, field)                    \
    void Audio::fn(VoiceId id, float x) {          \
        std::lock_guard lk(mu_);                   \
        for (auto& v : voices_)                    \
            if (v.id == id) v.field = x;           \
    }
OC_VOICE_SET(setVolume, volume)
OC_VOICE_SET(setPan, pan)
OC_VOICE_SET(setPitch, pitch)
#undef OC_VOICE_SET

void Audio::pushGameAudio(const int16_t* frames, size_t count, double rate) {
    if (!device_ || rate <= 0) return;
    std::lock_guard lk(mu_);
    double step = rate / kRate;  // source frames per output frame
    // Linear resampling, carrying the fractional position across calls.
    double pos = resamplePos_;
    while (pos < (double)count) {
        size_t i = (size_t)pos;
        double f = pos - (double)i;
        int16_t l0 = i == 0 ? lastL_ : frames[(i - 1) * 2], r0 = i == 0 ? lastR_ : frames[(i - 1) * 2 + 1];
        int16_t l1 = frames[i * 2], r1 = frames[i * 2 + 1];
        float l = (float)((l0 + (l1 - l0) * f) / 32768.0), r = (float)((r0 + (r1 - r0) * f) / 32768.0);
        if (ringCount_ < kRingFrames) {
            ring_[ringWrite_ * 2] = l;
            ring_[ringWrite_ * 2 + 1] = r;
            ringWrite_ = (ringWrite_ + 1) % kRingFrames;
            ++ringCount_;
        }
        pos += step;
    }
    resamplePos_ = pos - (double)count;
    if (count) {
        lastL_ = frames[(count - 1) * 2];
        lastR_ = frames[(count - 1) * 2 + 1];
    }
}

size_t Audio::gameQueued() const {
    std::lock_guard lk(mu_);
    return ringCount_;
}

void Audio::clearGameAudio() {
    std::lock_guard lk(mu_);
    ringRead_ = ringWrite_ = ringCount_ = 0;
    resamplePos_ = 0;
    lastL_ = lastR_ = 0;
}

void Audio::recordTo(FILE* raw) {
    record_ = raw;
    if (device_) SDL_PauseAudioDevice(device_, raw ? 1 : 0);
}

void Audio::recordFrame() {
    if (!record_) return;
    float out[800 * 2] = {};
    mix(out, 800);
    std::fwrite(out, sizeof out, 1, record_);
}

void SDLCALL Audio::callback(void* self, Uint8* stream, int len) {
    auto* a = static_cast<Audio*>(self);
    int frames = len / (int)(sizeof(float) * 2);
    auto* out = reinterpret_cast<float*>(stream);
    std::fill(out, out + frames * 2, 0.0f);
    a->mix(out, frames);
}

void Audio::mix(float* out, int frames) {
    std::lock_guard lk(mu_);
    for (auto& v : voices_) {
        const auto& smp = v.clip->samples;
        const size_t n = smp.size() / 2;
        if (!n) continue;
        float gl = v.volume * master_ * std::min(1.0f, 1.0f - v.pan);
        float gr = v.volume * master_ * std::min(1.0f, 1.0f + v.pan);
        for (int i = 0; i < frames; ++i) {
            size_t p = (size_t)v.pos;
            if (p >= n) {
                if (!v.loop) break;
                v.pos = std::fmod(v.pos, (double)n);
                p = (size_t)v.pos;
            }
            out[i * 2] += smp[p * 2] * gl;
            out[i * 2 + 1] += smp[p * 2 + 1] * gr;
            v.pos += v.pitch;
        }
    }
    std::erase_if(voices_, [](const Voice& v) { return !v.loop && v.pos >= v.clip->samples.size() / 2; });
    static const bool dbg = getenv("OC_AUDIO_DEBUG");
    if (dbg) {
        static Uint32 lastT = 0;
        static long under = 0, calls = 0;
        ++calls;
        if ((size_t)frames > ringCount_) under += frames - (long)ringCount_;
        Uint32 t = SDL_GetTicks();
        if (t - lastT > 1000) {
            std::fprintf(stderr, "[audio] queued=%zu underrun=%ld calls=%ld voices=%zu master=%.2f\n", ringCount_, under,
                         calls, voices_.size(), master_);
            lastT = t, under = 0, calls = 0;
        }
    }
    for (int i = 0; i < frames && ringCount_; ++i) {
        out[i * 2] += ring_[ringRead_ * 2] * master_;
        out[i * 2 + 1] += ring_[ringRead_ * 2 + 1] * master_;
        ringRead_ = (ringRead_ + 1) % kRingFrames;
        --ringCount_;
    }
    for (int i = 0; i < frames * 2; ++i) out[i] = std::clamp(out[i], -1.0f, 1.0f);
}

}  // namespace oc

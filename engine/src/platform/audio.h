#pragma once
// Small software mixer on an SDL2 audio device: decoded WAV clips, any number
// of voices, per-voice volume/pan/pitch/loop. Output is float stereo 48 kHz.
// A separate ring buffer takes the emulator's audio (resampled on push).
#include <SDL.h>

#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace oc {

using VoiceId = uint32_t;

class Audio {
public:
    bool init();
    void shutdown();

    // Decode (and cache) a WAV file; returns false if it can't be read.
    bool load(const std::string& path);
    VoiceId play(const std::string& path, float volume = 1, float pan = 0, float pitch = 1,
                 bool loop = false);
    void stop(VoiceId v);
    void stopAll();
    bool playing(VoiceId v) const;
    // Playback position of a voice in source frames (48 kHz), 0 if not playing.
    double position(VoiceId v) const;
    void setVolume(VoiceId v, float volume);
    void setPan(VoiceId v, float pan);
    void setPitch(VoiceId v, float pitch);
    void setMasterVolume(float v) { master_ = v; }
    float masterVolume() const { return master_; }

    // Emulator audio: interleaved int16 stereo at `rate` Hz.
    void pushGameAudio(const int16_t* frames, size_t count, double rate);
    // Frames of game audio queued (at 48 kHz), for pacing.
    size_t gameQueued() const;
    void clearGameAudio();

    // Recording: the device stops, and each recordFrame() mixes one 60 fps
    // frame's worth (800 frames) as float stereo into `raw`.
    void recordTo(FILE* raw);
    void recordFrame();

private:
    struct Clip {
        std::vector<float> samples;  // stereo interleaved, 48 kHz
    };
    struct Voice {
        VoiceId id;
        std::shared_ptr<Clip> clip;
        double pos = 0;
        float volume = 1, pan = 0, pitch = 1;
        bool loop = false;
    };
    static void SDLCALL callback(void* self, Uint8* stream, int len);
    void mix(float* out, int frames);

    SDL_AudioDeviceID device_ = 0;
    std::unordered_map<std::string, std::shared_ptr<Clip>> clips_;
    std::vector<Voice> voices_;
    mutable std::mutex mu_;
    VoiceId next_ = 1;
    float master_ = 1;
    FILE* record_ = nullptr;

    std::vector<float> ring_;  // game audio, stereo 48 kHz
    size_t ringRead_ = 0, ringWrite_ = 0, ringCount_ = 0;
    double resamplePos_ = 0;
    int16_t lastL_ = 0, lastR_ = 0;
};

}  // namespace oc

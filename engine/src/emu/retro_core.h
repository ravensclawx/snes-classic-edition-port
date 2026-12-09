#pragma once
// Minimal libretro frontend for a software-rendered core (snes9x by
// default). One core instance at a time: libretro callbacks are global.
#include <cstdint>
#include <string>
#include <vector>

namespace oc {

class RetroCore {
public:
    ~RetroCore() { unload(); }

    bool load(const std::string& corePath, const std::string& romPath, const std::string& systemDir);
    void unload();

    // Joypad state per port: bit i = RETRO_DEVICE_ID_JOYPAD_i.
    void setButtons(int port, uint16_t mask) { if (port >= 0 && port < 2) buttons_[port] = mask; }
    void runFrame();
    void reset();

    // Last video frame, RGBA8888 packed (width x height).
    const std::vector<uint8_t>& frame() const { return frame_; }
    unsigned width() const { return width_; }
    unsigned height() const { return height_; }
    double fps() const { return fps_; }
    double sampleRate() const { return sampleRate_; }
    // Audio produced by the last runFrame (interleaved stereo int16).
    std::vector<int16_t>& audio() { return audio_; }

    bool serialize(std::vector<uint8_t>& out) const;
    bool unserialize(const std::vector<uint8_t>& in);
    bool saveState(const std::string& path) const;
    bool loadState(const std::string& path);
    bool saveSram(const std::string& path) const;
    bool loadSram(const std::string& path);

    // Callbacks (public for the C trampolines).
    bool environment(unsigned cmd, void* data);
    void video(const void* data, unsigned w, unsigned h, size_t pitch);
    int16_t inputState(unsigned port, unsigned device, unsigned index, unsigned id) const;

private:
    void* lib_ = nullptr;
    bool loaded_ = false;
    std::string systemDir_;
    int pixelFormat_ = 0;  // RETRO_PIXEL_FORMAT_*
    std::vector<uint8_t> frame_;
    unsigned width_ = 256, height_ = 240;
    double fps_ = 60.0988, sampleRate_ = 48000;
    std::vector<int16_t> audio_;
    uint16_t buttons_[2] = {0, 0};
    std::vector<uint8_t> romData_;

    struct Api;
    Api* api_ = nullptr;
};

}  // namespace oc

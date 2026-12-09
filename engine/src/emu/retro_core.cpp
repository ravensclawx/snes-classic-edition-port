#include "emu/retro_core.h"

#include <libretro.h>

#ifndef CLOVER_STATIC_CORE
#include <dlfcn.h>
#endif

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>

namespace oc {

struct RetroCore::Api {
    void (*init)();
    void (*deinit)();
    void (*set_environment)(retro_environment_t);
    void (*set_video_refresh)(retro_video_refresh_t);
    void (*set_audio_sample)(retro_audio_sample_t);
    void (*set_audio_sample_batch)(retro_audio_sample_batch_t);
    void (*set_input_poll)(retro_input_poll_t);
    void (*set_input_state)(retro_input_state_t);
    void (*get_system_av_info)(retro_system_av_info*);
    bool (*load_game)(const retro_game_info*);
    void (*unload_game)();
    void (*run)();
    void (*reset)();
    size_t (*serialize_size)();
    bool (*serialize)(void*, size_t);
    bool (*unserialize)(const void*, size_t);
    void* (*get_memory_data)(unsigned);
    size_t (*get_memory_size)(unsigned);
};

static RetroCore* g_core = nullptr;

static bool envCb(unsigned cmd, void* data) { return g_core && g_core->environment(cmd, data); }
static void videoCb(const void* d, unsigned w, unsigned h, size_t pitch) {
    if (g_core) g_core->video(d, w, h, pitch);
}
static void audioSampleCb(int16_t l, int16_t r) {
    if (!g_core) return;
    g_core->audio().push_back(l);
    g_core->audio().push_back(r);
}
static size_t audioBatchCb(const int16_t* d, size_t frames) {
    if (g_core) g_core->audio().insert(g_core->audio().end(), d, d + frames * 2);
    return frames;
}
static void inputPollCb() {}
static int16_t inputStateCb(unsigned port, unsigned device, unsigned index, unsigned id) {
    return g_core ? g_core->inputState(port, device, index, id) : 0;
}
static void logCb(enum retro_log_level level, const char* fmt, ...) {
    if (level < RETRO_LOG_WARN) return;
    va_list ap;
    va_start(ap, fmt);
    std::fprintf(stderr, "[core] ");
    std::vfprintf(stderr, fmt, ap);
    va_end(ap);
}

static bool slurp(const std::string& path, std::vector<uint8_t>& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), {});
    return true;
}

bool RetroCore::load(const std::string& corePath, const std::string& romPath, const std::string& systemDir) {
    unload();
    systemDir_ = systemDir;
    api_ = new Api{};
    bool ok = true;
#ifdef CLOVER_STATIC_CORE
    // Consoles have no dlopen: the core is linked in (corePath unused).
    (void)corePath;
    *api_ = Api{retro_init, retro_deinit, retro_set_environment, retro_set_video_refresh,
                retro_set_audio_sample, retro_set_audio_sample_batch, retro_set_input_poll,
                retro_set_input_state, retro_get_system_av_info, retro_load_game, retro_unload_game,
                retro_run, retro_reset, retro_serialize_size, retro_serialize, retro_unserialize,
                retro_get_memory_data, retro_get_memory_size};
#else
    lib_ = dlopen(corePath.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!lib_) {
        std::fprintf(stderr, "[emu] %s\n", dlerror());
        delete api_;
        api_ = nullptr;
        return false;
    }
    auto sym = [&](auto& fn, const char* name) {
        fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(dlsym(lib_, name));
        if (!fn) {
            std::fprintf(stderr, "[emu] missing %s\n", name);
            ok = false;
        }
    };
    sym(api_->init, "retro_init");
    sym(api_->deinit, "retro_deinit");
    sym(api_->set_environment, "retro_set_environment");
    sym(api_->set_video_refresh, "retro_set_video_refresh");
    sym(api_->set_audio_sample, "retro_set_audio_sample");
    sym(api_->set_audio_sample_batch, "retro_set_audio_sample_batch");
    sym(api_->set_input_poll, "retro_set_input_poll");
    sym(api_->set_input_state, "retro_set_input_state");
    sym(api_->get_system_av_info, "retro_get_system_av_info");
    sym(api_->load_game, "retro_load_game");
    sym(api_->unload_game, "retro_unload_game");
    sym(api_->run, "retro_run");
    sym(api_->reset, "retro_reset");
    sym(api_->serialize_size, "retro_serialize_size");
    sym(api_->serialize, "retro_serialize");
    sym(api_->unserialize, "retro_unserialize");
    sym(api_->get_memory_data, "retro_get_memory_data");
    sym(api_->get_memory_size, "retro_get_memory_size");
#endif
    if (!ok) {
        unload();
        return false;
    }
    g_core = this;
    std::printf("[emu] init\n");
    api_->set_environment(envCb);
    api_->init();
    api_->set_video_refresh(videoCb);
    api_->set_audio_sample(audioSampleCb);
    api_->set_audio_sample_batch(audioBatchCb);
    api_->set_input_poll(inputPollCb);
    api_->set_input_state(inputStateCb);

    if (!slurp(romPath, romData_)) {
        std::fprintf(stderr, "[emu] cannot read %s\n", romPath.c_str());
        unload();
        return false;
    }
    retro_game_info info{};
    info.path = romPath.c_str();
    info.data = romData_.data();
    info.size = romData_.size();
    std::printf("[emu] load_game %s (%zu bytes)\n", romPath.c_str(), romData_.size());
    if (!api_->load_game(&info)) {
        std::fprintf(stderr, "[emu] core refused %s\n", romPath.c_str());
        api_->deinit();
        unload();
        return false;
    }
    loaded_ = true;
    retro_system_av_info av{};
    api_->get_system_av_info(&av);
    if (av.timing.fps > 0) fps_ = av.timing.fps;
    if (av.timing.sample_rate > 0) sampleRate_ = av.timing.sample_rate;
    width_ = av.geometry.base_width ? av.geometry.base_width : 256;
    height_ = av.geometry.base_height ? av.geometry.base_height : 240;
    frame_.assign((size_t)width_ * height_ * 4, 0);
    std::printf("[emu] %s: %ux%u @ %.3f fps, %.0f Hz\n", romPath.c_str(), width_, height_, fps_, sampleRate_);
    return true;
}

void RetroCore::unload() {
    if (api_ && loaded_) {
        api_->unload_game();
        api_->deinit();
    }
    loaded_ = false;
    delete api_;
    api_ = nullptr;
#ifndef CLOVER_STATIC_CORE
    if (lib_) dlclose(lib_);
#endif
    lib_ = nullptr;
    if (g_core == this) g_core = nullptr;
}

bool RetroCore::environment(unsigned cmd, void* data) {
    switch (cmd) {
    case RETRO_ENVIRONMENT_GET_CAN_DUPE:
        *static_cast<bool*>(data) = true;
        return true;
    case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT: {
        int f = *static_cast<const int*>(data);
        if (f != RETRO_PIXEL_FORMAT_XRGB8888 && f != RETRO_PIXEL_FORMAT_RGB565) return false;
        pixelFormat_ = f;
        return true;
    }
    case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
    case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
        *static_cast<const char**>(data) = systemDir_.c_str();
        return true;
    case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
        static_cast<retro_log_callback*>(data)->log = logCb;
        return true;
    case RETRO_ENVIRONMENT_GET_VARIABLE: {
        auto* v = static_cast<retro_variable*>(data);
        // The SNES Classic's picture: 224 lines, no overscan.
        static const struct {
            const char* key;
            const char* value;
        } kVars[] = {{"snes9x_overscan", "enabled"},
                     {"snes9x_region", "auto"},
                     {"snes9x_block_invalid_vram_access", "enabled"}};
        for (auto& kv : kVars)
            if (v->key && std::strcmp(v->key, kv.key) == 0) {
                v->value = kv.value;
                return true;
            }
        v->value = nullptr;
        return false;
    }
    case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
        *static_cast<bool*>(data) = false;
        return true;
    case RETRO_ENVIRONMENT_GET_INPUT_BITMASKS:
        return true;
    case RETRO_ENVIRONMENT_SET_GEOMETRY:
    case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
    case RETRO_ENVIRONMENT_SET_VARIABLES:
    case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
    case RETRO_ENVIRONMENT_SET_CONTROLLER_INFO:
    case RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME:
    case RETRO_ENVIRONMENT_SET_PERFORMANCE_LEVEL:
    case RETRO_ENVIRONMENT_SET_MEMORY_MAPS:
        return true;
    default:
        return false;
    }
}

void RetroCore::video(const void* data, unsigned w, unsigned h, size_t pitch) {
    if (!data) return;  // dupe: keep the last frame
    if (w != width_ || h != height_ || frame_.size() != (size_t)w * h * 4) {
        width_ = w;
        height_ = h;
        frame_.assign((size_t)w * h * 4, 0);
    }
    for (unsigned y = 0; y < h; ++y) {
        uint8_t* out = &frame_[(size_t)y * w * 4];
        const uint8_t* row = static_cast<const uint8_t*>(data) + y * pitch;
        if (pixelFormat_ == RETRO_PIXEL_FORMAT_XRGB8888) {
            auto* px = reinterpret_cast<const uint32_t*>(row);
            for (unsigned x = 0; x < w; ++x) {
                uint32_t p = px[x];
                out[x * 4 + 0] = (p >> 16) & 0xff;
                out[x * 4 + 1] = (p >> 8) & 0xff;
                out[x * 4 + 2] = p & 0xff;
                out[x * 4 + 3] = 255;
            }
        } else {
            auto* px = reinterpret_cast<const uint16_t*>(row);
            for (unsigned x = 0; x < w; ++x) {
                uint16_t p = px[x];
                out[x * 4 + 0] = (uint8_t)(((p >> 11) & 31) * 255 / 31);
                out[x * 4 + 1] = (uint8_t)(((p >> 5) & 63) * 255 / 63);
                out[x * 4 + 2] = (uint8_t)((p & 31) * 255 / 31);
                out[x * 4 + 3] = 255;
            }
        }
    }
}

int16_t RetroCore::inputState(unsigned port, unsigned device, unsigned, unsigned id) const {
    if (port >= 2 || (device & RETRO_DEVICE_MASK) != RETRO_DEVICE_JOYPAD) return 0;
    if (id == RETRO_DEVICE_ID_JOYPAD_MASK) return (int16_t)buttons_[port];
    return (buttons_[port] >> id) & 1;
}

void RetroCore::runFrame() {
    if (!loaded_) return;
    audio_.clear();
    g_core = this;
    api_->run();
}

void RetroCore::reset() {
    if (loaded_) api_->reset();
}

bool RetroCore::serialize(std::vector<uint8_t>& out) const {
    if (!loaded_) return false;
    size_t n = api_->serialize_size();
    out.resize(n);
    return n && api_->serialize(out.data(), n);
}

bool RetroCore::unserialize(const std::vector<uint8_t>& in) {
    return loaded_ && !in.empty() && api_->unserialize(in.data(), in.size());
}

bool RetroCore::saveState(const std::string& path) const {
    if (!loaded_) return false;
    size_t n = api_->serialize_size();
    std::vector<uint8_t> buf(n);
    if (!n || !api_->serialize(buf.data(), n)) return false;
    std::ofstream f(path, std::ios::binary);
    return (bool)f.write(reinterpret_cast<const char*>(buf.data()), (std::streamsize)n);
}

bool RetroCore::loadState(const std::string& path) {
    if (!loaded_) return false;
    std::vector<uint8_t> buf;
    if (!slurp(path, buf) || buf.empty()) return false;
    return api_->unserialize(buf.data(), buf.size());
}

bool RetroCore::saveSram(const std::string& path) const {
    if (!loaded_) return false;
    void* d = api_->get_memory_data(RETRO_MEMORY_SAVE_RAM);
    size_t n = api_->get_memory_size(RETRO_MEMORY_SAVE_RAM);
    if (!d || !n) return false;
    std::ofstream f(path, std::ios::binary);
    return (bool)f.write(static_cast<const char*>(d), (std::streamsize)n);
}

bool RetroCore::loadSram(const std::string& path) {
    if (!loaded_) return false;
    void* d = api_->get_memory_data(RETRO_MEMORY_SAVE_RAM);
    size_t n = api_->get_memory_size(RETRO_MEMORY_SAVE_RAM);
    std::vector<uint8_t> buf;
    if (!d || !n || !slurp(path, buf)) return false;
    std::memcpy(d, buf.data(), std::min(n, buf.size()));
    return true;
}

}  // namespace oc

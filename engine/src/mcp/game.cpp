#include "mcp/game.h"

#include "emu/retro_core.h"

#include <libretro.h>
#include <stb_image_write.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <nlohmann/json.hpp>
#include <sstream>

namespace fs = std::filesystem;

namespace oc::mcp {

// ---------------------------------------------------------------- input

// In a game the pad is read by position, as on a Super NES controller: the
// right face button is A, the bottom one B, top X, left Y.
static uint16_t padMask(const Input& in, int p) {
    uint16_t m = 0;
    auto set = [&](unsigned id, bool on) { m |= (uint16_t)on << id; };
    float lx = in.axis(Axis::LX, p), ly = in.axis(Axis::LY, p);
    set(RETRO_DEVICE_ID_JOYPAD_A, in.down(Btn::B, p));
    set(RETRO_DEVICE_ID_JOYPAD_B, in.down(Btn::A, p));
    set(RETRO_DEVICE_ID_JOYPAD_X, in.down(Btn::Y, p));
    set(RETRO_DEVICE_ID_JOYPAD_Y, in.down(Btn::X, p));
    set(RETRO_DEVICE_ID_JOYPAD_L, in.down(Btn::L, p) || in.down(Btn::ZL, p));
    set(RETRO_DEVICE_ID_JOYPAD_R, in.down(Btn::R, p) || in.down(Btn::ZR, p));
    set(RETRO_DEVICE_ID_JOYPAD_SELECT, in.down(Btn::Minus, p));
    set(RETRO_DEVICE_ID_JOYPAD_START, in.down(Btn::Plus, p));
    set(RETRO_DEVICE_ID_JOYPAD_UP, in.down(Btn::Up, p) || ly < -0.5f);
    set(RETRO_DEVICE_ID_JOYPAD_DOWN, in.down(Btn::Down, p) || ly > 0.5f);
    set(RETRO_DEVICE_ID_JOYPAD_LEFT, in.down(Btn::Left, p) || lx < -0.5f);
    set(RETRO_DEVICE_ID_JOYPAD_RIGHT, in.down(Btn::Right, p) || lx > 0.5f);
    return m;
}

// ---------------------------------------------------------------- rollback
//
// The rollback is the recent past of a play session, kept the way canoe keeps
// it: chapters of up to kChapter frames, each a snapshot of the machine at its
// start (N.break) and the pads for every frame after it (N.inputs). Rewinding
// replays a chapter from its snapshot; the menu's My Play demo replays the
// last chapters. final.state is the machine when the player pressed Reset.

constexpr int kChapter = 600;      // frames (10 s)
constexpr size_t kMaxChapters = 30;  // 5 minutes

struct Chapter {
    std::vector<uint8_t> state;
    std::vector<uint32_t> pads;  // p1 | p2 << 16, one per frame
};

using Rollback = std::deque<Chapter>;

static bool slurp(const fs::path& p, std::vector<uint8_t>& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

static std::string clock(long frames) {
    long s = frames / 60;
    char b[32];
    std::snprintf(b, sizeof b, "%ldm%02lds", s / 60, s % 60);
    return b;
}

static void writeInputs(const fs::path& p, const Chapter& c) {
    std::ofstream f(p);
    f << "# Inputs clover-snes 1\n";
    char b[16];
    for (uint32_t v : c.pads) {
        std::snprintf(b, sizeof b, "%08x\n", v);
        f << b;
    }
    // The menu reads a chapter's length from this line (system.get_replay_file_duration).
    f << "# Total " << clock((long)c.pads.size()) << " (frame " << c.pads.size() << ")\n";
}

static bool readInputs(const fs::path& p, std::vector<uint32_t>& pads) {
    std::ifstream f(p);
    if (!f) return false;
    pads.clear();
    for (std::string l; std::getline(f, l);) {
        if (l.empty() || l[0] == '#') continue;
        pads.push_back((uint32_t)std::stoul(l, nullptr, 16));
    }
    return true;
}

static uint64_t fnv1a(const std::vector<uint8_t>& d) {
    uint64_t h = 1469598103934665603ull;
    for (uint8_t b : d) h = (h ^ b) * 1099511628211ull;
    return h;
}

static std::string hashHex(const std::vector<uint8_t>& d) {
    char b[24];
    std::snprintf(b, sizeof b, "%016llx", (unsigned long long)fnv1a(d));
    return b;
}

static bool loadRollback(const fs::path& dir, Rollback& rb, std::vector<uint8_t>* final) {
    rb.clear();
    std::error_code ec;
    for (int i = 0;; ++i) {
        Chapter c;
        if (!slurp(dir / (std::to_string(i) + ".break"), c.state) ||
            !readInputs(dir / (std::to_string(i) + ".inputs"), c.pads))
            break;
        rb.push_back(std::move(c));
    }
    if (final && !slurp(dir / "final.state", *final)) return false;
    return !rb.empty() || final;
}

static bool writeRollback(const fs::path& dir, const Rollback& rb, const std::vector<uint8_t>& final,
                          const std::vector<uint8_t>& sram) {
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    int i = 0;
    for (const Chapter& c : rb) {
        std::ofstream(dir / (std::to_string(i) + ".break"), std::ios::binary)
            .write((const char*)c.state.data(), (std::streamsize)c.state.size());
        writeInputs(dir / (std::to_string(i) + ".inputs"), c);
        ++i;
    }
    std::ofstream f(dir / "final.state", std::ios::binary);
    f.write((const char*)final.data(), (std::streamsize)final.size());
    if (!sram.empty()) std::ofstream(dir / "sram.hash") << hashHex(sram);
    return (bool)f;
}

static long rollbackFrames(const Rollback& rb) {
    long n = 0;
    for (auto& c : rb) n += (long)c.pads.size();
    return n;
}

// ---------------------------------------------------------------- screen

struct Screen {
    Renderer& gfx;
    TextureId tex = 0, frame = 0;
    unsigned w = 0, h = 0;
    std::string mode;

    ~Screen() {
        if (tex) gfx.destroyTexture(tex);
        if (frame) gfx.destroyTexture(frame);
    }
    void upload(const uint8_t* rgba, unsigned fw, unsigned fh) {
        if (!tex || w != fw || h != fh) {
            if (tex) gfx.destroyTexture(tex);
            tex = gfx.createDynamicTexture(fw, fh, mode == "pixel-perfect");
            w = fw, h = fh;
        }
        gfx.updateTexture(tex, rgba);
    }
    // The picture's place, as the decorative frames cut it: 224 lines tripled,
    // 8:7 pixels ("4:3") or square ones (pixel perfect).
    void rect(float& x, float& y, float& dw, float& dh) const {
        dh = 672;
        dw = mode == "pixel-perfect" ? 768 : 877;
        x = std::floor((kCanvasW - dw) / 2);
        y = 24;
    }
    void draw(float alpha, float dim = 0) {
        if (frame) gfx.drawRect(frame, 0, 0, kCanvasW, kCanvasH, {1, 1, 1, alpha});
        if (!tex) return;
        float x, y, dw, dh;
        rect(x, y, dw, dh);
        gfx.drawRect(tex, x, y, dw, dh, {1, 1, 1, alpha});
        if (mode == "crt-filter") {
            float line = dh / 224;
            for (int i = 0; i < 224; ++i)
                gfx.drawRect(0, x, y + i * line + line * 0.6f, dw, line * 0.4f, {0, 0, 0, 0.3f * alpha});
        }
        if (dim > 0) gfx.drawRect(0, x, y, dw, dh, {0, 0, 0, dim * alpha});
    }
};

// ---------------------------------------------------------------- rewind UI (canoe's rollback-ui)

struct Atlas {
    Renderer& gfx;
    TextureId tex = 0;
    uint32_t tw = 1, th = 1;
    std::map<std::string, SDL_Rect> rects;

    explicit Atlas(Renderer& g, const std::string& dir) : gfx(g) {
        tex = gfx.loadTexture(dir + "/ui.png");
        if (!tex) return;
        gfx.textureSize(tex, tw, th);
        std::ifstream f(dir + "/ui.json");
        auto j = nlohmann::json::parse(f, nullptr, false);
        if (!j.is_object()) return;
        for (auto& fr : j.value("frames", nlohmann::json::array())) {
            std::string n = fr.value("filename", "");
            while (!n.empty() && n.back() == ' ') n.pop_back();
            if (size_t d = n.find(".png"); d != std::string::npos) n = n.substr(0, d);
            while (!n.empty() && n.back() == ' ') n.pop_back();
            auto r = fr["frame"];
            rects[n] = {r.value("x", 0), r.value("y", 0), r.value("w", 0), r.value("h", 0)};
        }
    }
    ~Atlas() {
        if (tex) gfx.destroyTexture(tex);
    }
    // Draws a sprite centred on (cx, cy).
    void draw(const std::string& n, float cx, float cy, float a = 1, float sx = 1, float sy = 1) {
        auto it = rects.find(n);
        if (!tex || it == rects.end()) return;
        const SDL_Rect& r = it->second;
        float w = r.w * sx, h = r.h * sy;
        gfx.drawRect(tex, cx - w / 2, cy - h / 2, w, h, {1, 1, 1, a}, (float)r.x / tw, (float)r.y / th,
                     (float)(r.x + r.w) / tw, (float)(r.y + r.h) / th);
    }
    // Four mirrored copies of a quarter (top-right) make a disc centred on (cx, cy).
    void quarterDisc(const std::string& n, float cx, float cy, float a) {
        auto it = rects.find(n);
        if (!tex || it == rects.end()) return;
        const SDL_Rect& r = it->second;
        float u0 = (float)r.x / tw, v0 = (float)r.y / th, u1 = (float)(r.x + r.w) / tw, v1 = (float)(r.y + r.h) / th;
        float w = (float)r.w, h = (float)r.h;
        gfx.drawRect(tex, cx, cy - h, w, h, {1, 1, 1, a}, u0, v0, u1, v1);
        gfx.drawRect(tex, cx - w, cy - h, w, h, {1, 1, 1, a}, u1, v0, u0, v1);
        gfx.drawRect(tex, cx, cy, w, h, {1, 1, 1, a}, u0, v1, u1, v0);
        gfx.drawRect(tex, cx - w, cy, w, h, {1, 1, 1, a}, u1, v1, u0, v0);
    }
    void drawLeft(const std::string& n, float x, float cy, float a = 1, float sx = 1) {
        auto it = rects.find(n);
        if (it != rects.end()) draw(n, x + it->second.w * sx / 2, cy, a, sx, 1);
    }
    float width(const std::string& n) const {
        auto it = rects.find(n);
        return it == rects.end() ? 0 : (float)it->second.w;
    }
    // "m:ss.d"
    void time(long frames, float cx, float cy, float a) {
        long tenths = frames / 6;
        std::string s = std::to_string(tenths / 600) + ":" + (tenths / 10 % 60 < 10 ? "0" : "") +
                        std::to_string(tenths / 10 % 60) + "." + std::to_string(tenths % 10);
        float w = 0;
        for (char c : s) w += c == ':' || c == '.' ? 8 : 20;
        float x = cx - w / 2;
        for (char c : s) {
            std::string n = c == ':' ? "num_colon" : c == '.' ? "num_dot" : std::string("num_") + c;
            float cw = c == ':' || c == '.' ? 8 : 20;
            draw(n, x + cw / 2, cy, a);
            x += cw;
        }
    }
};

// Frames of one chapter, decoded by replaying it, kept every kStride frames.
constexpr int kStride = 2;

struct ChapterFrames {
    int chapter = -1;
    std::vector<std::vector<uint8_t>> rgba;
    std::vector<std::pair<unsigned, unsigned>> size;
};

static void decodeChapter(RetroCore& core, const Rollback& rb, int ci, ChapterFrames& out) {
    out.chapter = ci;
    out.rgba.clear();
    out.size.clear();
    const Chapter& c = rb[ci];
    core.unserialize(c.state);
    for (size_t f = 0; f < c.pads.size(); ++f) {
        core.setButtons(0, c.pads[f] & 0xffff);
        core.setButtons(1, c.pads[f] >> 16);
        core.runFrame();
        if (f % kStride == 0) {
            out.rgba.push_back(core.frame());
            out.size.push_back({core.width(), core.height()});
        }
    }
}

// Puts the core at frame pos of the rollback (pads replayed), and trims the
// rollback to end there.
static void seekTo(RetroCore& core, Rollback& rb, long pos) {
    long base = 0;
    for (size_t i = 0; i < rb.size(); ++i) {
        long n = (long)rb[i].pads.size();
        if (pos <= base + n || i + 1 == rb.size()) {
            long k = std::min(n, pos - base);
            core.unserialize(rb[i].state);
            for (long f = 0; f < k; ++f) {
                core.setButtons(0, rb[i].pads[f] & 0xffff);
                core.setButtons(1, rb[i].pads[f] >> 16);
                core.runFrame();
            }
            rb[i].pads.resize(k);
            rb.resize(i + 1);
            if (rb.back().pads.empty()) rb.pop_back();
            return;
        }
        base += n;
    }
}

// ---------------------------------------------------------------- the game

static bool pollWindow(SDL_Window* window, Input& input) {
    SDL_Event e;
    bool quit = false;
    while (SDL_PollEvent(&e)) {
        input.handleEvent(e);
        if (e.type == SDL_QUIT) quit = true;
        if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_F11) {
            bool fs = SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN_DESKTOP;
            SDL_SetWindowFullscreen(window, fs ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP);
        }
    }
    input.poll();
    return quit || input.scriptDone();
}

enum class RewindResult { Resume, Cancel, Quit };

// canoe's rewind screen: hold L (or left) to go back, R (or right) forward,
// Y to play or pause, Start or A to carry on from here after a count of
// three, B to go back to the menu. Buttons go by label, as in the menu.
static RewindResult rewindScreen(SDL_Window* window, Renderer& gfx, Input& input, Audio& audio, RetroCore& core,
                                 Screen& screen, Rollback& rb, const std::string& uiDir, long& posOut) {
    Atlas ui(gfx, uiDir);
    const long total = rollbackFrames(rb);
    double pos = (double)total;
    ChapterFrames cache;
    bool playing = false;
    double held = 0, countdown = -1;
    Uint64 last = SDL_GetPerformanceCounter();
    const double freq = (double)SDL_GetPerformanceFrequency();
    std::string snd = uiDir + "/";
    auto sfx = [&](const char* n) { audio.play(snd + n); };
    for (const char* n : {"SE_SYS_Cancel.wav", "SE_SYS_Click_Replay.wav", "SE_SYS_Click.wav", "SE_SYS_Count.wav",
                          "SE_SYS_Cursor.wav"})
        audio.load(snd + n);
    input.freeze();

    while (true) {
        if (pollWindow(window, input)) return RewindResult::Quit;
        Uint64 now = SDL_GetPerformanceCounter();
        double dt = std::min(0.1, (now - last) / freq);
        last = now;

        bool back = input.down(Btn::L) || input.down(Btn::Left) || input.down(Btn::ZL);
        bool fwd = input.down(Btn::R) || input.down(Btn::Right) || input.down(Btn::ZR);
        if (countdown < 0) {
            if (back || fwd) {
                if (held == 0) sfx("SE_SYS_Cursor.wav");
                held += dt;
                playing = false;
                double speed = held < 1 ? 1 : held < 3 ? 3 : 6;  // x real time
                pos += (fwd ? 1 : -1) * speed * 60 * dt;
            } else {
                held = 0;
            }
            if (input.pressed(Btn::Y)) {
                playing = !playing;
                sfx("SE_SYS_Click.wav");
            }
            if (playing) pos += 60 * dt;
            if (input.pressed(Btn::Plus) || input.pressed(Btn::A)) {
                countdown = 3;
                playing = false;
                sfx("SE_SYS_Click_Replay.wav");
            } else if (input.pressed(Btn::B) || input.pressed(Btn::Home)) {
                sfx("SE_SYS_Cancel.wav");
                return RewindResult::Cancel;
            }
        } else {
            double before = countdown;
            countdown -= dt * 1.5;
            if (std::ceil(before) != std::ceil(countdown) && countdown > 0) sfx("SE_SYS_Count.wav");
            if (countdown <= 0) {
                posOut = (long)pos;
                return RewindResult::Resume;
            }
            if (input.pressed(Btn::B)) countdown = -1;  // changed their mind
        }
        pos = std::clamp(pos, 0.0, (double)total);
        if (pos >= total && playing) playing = false;

        // The frame at pos.
        long p = std::min((long)pos, total - 1), base = 0;
        int ci = 0;
        for (; ci + 1 < (int)rb.size() && p >= base + (long)rb[ci].pads.size(); ++ci) base += (long)rb[ci].pads.size();
        if (cache.chapter != ci) decodeChapter(core, rb, ci, cache);
        size_t k = std::min(cache.rgba.size() - 1, (size_t)((p - base) / kStride));
        if (!cache.rgba.empty()) screen.upload(cache.rgba[k].data(), cache.size[k].first, cache.size[k].second);

        gfx.beginFrame({0, 0, 0, 1});
        screen.draw(1, countdown < 0 ? 0.25f : 0.45f);
        float gx, gy, gw, gh;
        screen.rect(gx, gy, gw, gh);
        const float cx = kCanvasW / 2.0f;
        if (countdown < 0) {
            // Big arrows at the sides light up while held.
            ui.draw(back ? "arrow_L_on" : "arrow_L_off", gx - 70, kCanvasH / 2.0f);
            ui.draw(fwd ? "arrow_R_on" : "arrow_R_off", gx + gw + 70, kCanvasH / 2.0f);
            // Seek bar with a mark at every chapter.
            float bw = gw - 160, bx = cx - bw / 2, by = kCanvasH - 110;
            gfx.drawRect(0, bx, by - 3, bw, 6, {1, 1, 1, 0.35f});
            float played = total ? bw * (float)(pos / total) : 0;
            gfx.drawRect(0, bx, by - 3, played, 6, {1, 1, 1, 0.95f});
            long acc = 0;
            for (size_t i = 0; i + 1 < rb.size(); ++i) {
                acc += (long)rb[i].pads.size();
                ui.draw("seekbar_chapter", bx + bw * (float)acc / total, by);
            }
            ui.draw("seekbar_arrow", bx + played, by - 16);
            ui.time((long)pos, cx, by + 40, 1);
            // Hints: L/R rewind, Y play/stop, START resume, B back.
            float hy = 66;
            ui.draw("icon_L", gx + 80, hy);
            ui.draw("icon_R", gx + 170, hy);
            ui.draw("icon_Y", gx + 250, hy);
            ui.draw(playing ? "icon_stop" : "icon_play", gx + 290, hy);
            ui.draw("icon_start", gx + gw - 260, hy);
            ui.draw("icon_gameStart", gx + gw - 196, hy);
            ui.draw("icon_B", gx + gw - 130, hy);
            ui.draw("icon_back", gx + gw - 92, hy);
        } else {
            // A dark disc (round_black is its top-right quarter) behind the count.
            int n = std::max(1, (int)std::ceil(countdown));
            float cy = kCanvasH / 2.0f;
            ui.quarterDisc("round_black", cx, cy, 0.75f);
            ui.draw("count_0" + std::to_string(std::min(n, 3)), cx, cy, 1, 1.5f, 1.5f);
        }
        gfx.endFrame();
    }
}

GameResult runGame(SDL_Window* window, Renderer& gfx, Input& input, Audio& audio, const Paths& paths,
                   const Title& title, const Command& cmd, const std::string& corePath) {
    GameResult res;
    std::error_code ec;
    fs::create_directories(paths.systemDir(), ec);

    std::string rom = extractRom(paths, title);
    RetroCore core;
    if (rom.empty() || !core.load(corePath, rom, paths.systemDir())) {
        res.returnCode = 1;
        return res;
    }
    const bool demo = cmd.type == "super-play";
    if (!demo && !cmd.sram.empty()) {
        fs::create_directories(fs::path(cmd.sram).parent_path(), ec);
        core.loadSram(cmd.sram);
    }

    Screen screen{gfx};
    screen.mode = cmd.displayMode;
    if (!cmd.decorative.empty()) screen.frame = gfx.loadTexture(cmd.decorative + ".png");

    // What to play: a fresh start, a suspend point (resume), its rewind
    // (replay), or a demo: our own My Play chapters, or one of the console's
    // attract demos (canoe states we can't load: the game's own attract mode
    // runs instead).
    Rollback rb;
    std::vector<uint8_t> finalState;
    long demoEnd = -1;  // frames to play back in a My Play demo
    std::vector<uint32_t> demoPads;
    if (cmd.type == "resume-game") {
        fs::path dir = cmd.rollbackIn;
        if (!loadRollback(dir, rb, &finalState) || !core.unserialize(finalState)) {
            std::fprintf(stderr, "[game] could not load suspend point %s\n", cmd.rollbackIn.c_str());
            res.returnCode = -3;
            return res;
        }
        if (cmd.rollbackMode == "replay") {
            if (rb.empty()) {
                // Nothing to rewind through: the suspend point is all there is.
            } else {
                long pos = 0;
                std::string uiDir = paths.rootfs + "/usr/share/canoe/rollback-ui";
                audio.clearGameAudio();
                RewindResult r = rewindScreen(window, gfx, input, audio, core, screen, rb, uiDir, pos);
                if (r == RewindResult::Quit) {
                    res.quit = true;
                    return res;
                }
                if (r == RewindResult::Cancel) return res;  // no new suspend point: the menu keeps the old one
                seekTo(core, rb, pos);
            }
        }
    } else if (demo && cmd.stateIn.size() > 6 && cmd.stateIn.substr(cmd.stateIn.size() - 6) == ".break") {
        fs::path p = cmd.stateIn;
        int start = 0;
        try {
            start = std::stoi(p.stem().string());
        } catch (...) {
        }
        Rollback all;
        loadRollback(p.parent_path(), all, nullptr);
        if (start < (int)all.size() && core.unserialize(all[start].state)) {
            for (size_t i = start; i < all.size(); ++i)
                demoPads.insert(demoPads.end(), all[i].pads.begin(), all[i].pads.end());
            demoEnd = (long)demoPads.size();
        }
    }

    long playtime = 0;
    if (!cmd.timeIn.empty())
        if (std::ifstream t(cmd.timeIn); t) t >> playtime;

    const bool record = !demo && !cmd.rollbackOut.empty();
    auto startChapter = [&] {
        Chapter c;
        core.serialize(c.state);
        rb.push_back(std::move(c));
        while (rb.size() > kMaxChapters) rb.pop_front();
    };
    if (record && (rb.empty() || (long)rb.back().pads.size() >= kChapter)) startChapter();

    audio.clearGameAudio();
    input.freeze();  // the press that launched the game
    const float volume = std::clamp(title.volume / 100.0f, 0.0f, 1.0f);
    double acc = 0, played = 0, fadeIn = 0;
    long frameNo = 0;
    Uint64 last = SDL_GetPerformanceCounter();
    const double freq = (double)SDL_GetPerformanceFrequency();
    double resetHeld = 0;
    std::vector<int16_t> scaled;

    while (true) {
        if (pollWindow(window, input)) {
            res.quit = true;
            break;
        }
        Uint64 now = SDL_GetPerformanceCounter();
        double dt = std::min(0.1, (now - last) / freq);
        last = now;
        if (input.fixedStep) dt = 1.0 / 60.0;

        // Reset: Home/Guide or F1 at once, Select+Start held for a second.
        bool selStart = input.down(Btn::Minus) && input.down(Btn::Plus);
        resetHeld = selStart ? resetHeld + dt : 0;
        bool reset = input.pressed(Btn::Home) || resetHeld > 1.0;
        if (demo) {
            // Attract mode: any button ends it.
            for (int b = 0; b < (int)Btn::Count; ++b)
                if (input.pressed((Btn)b)) reset = true;
            if (demoEnd >= 0 ? frameNo >= demoEnd : played > 60) reset = true;
        }
        if (reset) break;

        acc += dt;
        int frames = 0;
        const double step = 1.0 / core.fps();
        while (acc >= step && frames < 4) {
            uint16_t p1 = 0, p2 = 0;
            if (demoEnd >= 0) {
                if (frameNo < demoEnd) p1 = demoPads[frameNo] & 0xffff, p2 = demoPads[frameNo] >> 16;
            } else if (!demo) {
                p1 = padMask(input, 0), p2 = padMask(input, 1);
            }
            core.setButtons(0, p1);
            core.setButtons(1, p2);
            if (record) {
                if ((long)rb.back().pads.size() >= kChapter) startChapter();
                rb.back().pads.push_back(p1 | (uint32_t)p2 << 16);
            }
            core.runFrame();
            ++frameNo;
            auto& a = core.audio();
            // Keep latency bounded: drop audio if the queue runs long.
            if (audio.gameQueued() < 48000 / 8) {
                scaled.resize(a.size());
                for (size_t i = 0; i < a.size(); ++i) scaled[i] = (int16_t)(a[i] * volume);
                audio.pushGameAudio(scaled.data(), scaled.size() / 2, core.sampleRate());
            }
            acc -= step;
            played += step;
            ++frames;
        }
        if (acc > step * 4) acc = 0;
        fadeIn += dt;

        screen.upload(core.frame().data(), core.width(), core.height());
        gfx.beginFrame({0, 0, 0, 1});
        screen.draw((float)std::clamp(fadeIn / 0.3, 0.0, 1.0));
        gfx.endFrame();
    }

    if (!demo && !res.quit) {
        std::vector<uint8_t> sram;
        if (core.saveSram(cmd.sram)) {
            std::ifstream f(cmd.sram, std::ios::binary);
            sram.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
            std::ofstream(cmd.sram + ".hash") << hashHex(sram);
        }
        // The suspend point the menu shows as the floating card.
        if (record) {
            core.serialize(finalState);
            fs::path dir = cmd.rollbackOut;
            fs::path folder = dir.has_filename() ? dir.parent_path() : dir.parent_path().parent_path();
            fs::create_directories(folder, ec);
            if (writeRollback(dir, rb, finalState, sram)) {
                stbi_write_png(cmd.screenshot.c_str(), (int)core.width(), (int)core.height(), 4,
                               core.frame().data(), (int)core.width() * 4);
                std::ofstream(cmd.timeOut) << (long)(playtime + played);
            }
        }
    }
    audio.clearGameAudio();
    input.freeze();
    return res;
}

}  // namespace oc::mcp

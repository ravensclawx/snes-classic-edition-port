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

constexpr int kChapter = 720;       // frames (12 s): canoe-shvc -rollback-snapshot-period 720
constexpr size_t kMaxChapters = 6;  // canoe keeps six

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
            if (size_t d = n.find(".png"); d != std::string::npos) n = n.substr(0, d);
            while (!n.empty() && n.back() == ' ') n.pop_back();
            auto r = fr["frame"];
            rects[n] = {r.value("x", 0), r.value("y", 0), r.value("w", 0), r.value("h", 0)};
        }
    }
    ~Atlas() {
        if (tex) gfx.destroyTexture(tex);
    }
    // canoe places most sprites by their centre; the seek bar's pieces and
    // the countdown bar by their left edge (px 0). y is the middle.
    void draw(const std::string& n, float x, float y, float a = 1, float sx = 1, float px = 0.5f) {
        auto it = rects.find(n);
        if (!tex || it == rects.end() || a <= 0) return;
        const SDL_Rect& r = it->second;
        float w = r.w * sx, h = (float)r.h;
        gfx.drawRect(tex, x - w * px, y - h / 2, w, h, {1, 1, 1, a}, (float)r.x / tw, (float)r.y / th,
                     (float)(r.x + r.w) / tw, (float)(r.y + r.h) / th);
    }
};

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

// canoe's rewind screen, as canoe-shvc runs it (one step per frame):
//   the replay plays from the oldest chapter towards the suspend point and
//   stops there; Y pauses and plays it; L goes back to a chapter's start (2 s
//   in, the one before), R on to the next, repeating while held; X back to
//   this chapter's start; START fills a one-second gauge and play goes on
//   from there; B goes back to the menu.
// Positions and sprites are canoe's, in its 1280x720 space.
static RewindResult rewindScreen(SDL_Window* window, Renderer& gfx, Input& input, Audio& audio, RetroCore& core,
                                 Screen& screen, const Rollback& rb, const std::vector<uint8_t>& finalState,
                                 const std::string& uiDir, float volume, int& chapterOut, long& frameOut) {
    Atlas ui(gfx, uiDir);
    const std::string snd = uiDir + "/";
    for (const char* n : {"SE_SYS_Cancel.wav", "SE_SYS_Click_Replay.wav", "SE_SYS_Click.wav", "SE_SYS_Count.wav",
                          "SE_SYS_Cursor.wav"})
        audio.load(snd + n);
    auto sfx = [&](const char* n) { audio.play(snd + n); };

    // The chapters, then the suspend point itself as a last one of no length.
    const int count = (int)rb.size() + 1;
    auto len = [&](int c) { return c < (int)rb.size() ? (long)rb[c].pads.size() : 0L; };
    long total = 0;
    for (int c = 0; c < count; ++c) total += len(c);

    int chapter = 0;
    long frame = 0;
    bool stopped = false;  // Y: the player paused it
    bool paused = false;   // nothing runs (stopped, at the end, counting, leaving)
    int countdown = 0, leaving = 0;
    float blink = 0, lTimer = 16 / 60.0f, rTimer = 16 / 60.0f;
    bool lWas = true, rWas = true;  // a button held on the way in isn't a press

    auto seek = [&](int c) {
        chapter = c;
        frame = 0;
        core.unserialize(c < (int)rb.size() ? rb[c].state : finalState);
    };
    seek(0);
    audio.clearGameAudio();
    input.freeze();
    std::vector<int16_t> scaled;

    double acc = 0;
    Uint64 last = SDL_GetPerformanceCounter();
    const double freq = (double)SDL_GetPerformanceFrequency();
    while (true) {
        if (pollWindow(window, input)) return RewindResult::Quit;
        Uint64 now = SDL_GetPerformanceCounter();
        double dt = std::min(0.1, (now - last) / freq);
        last = now;
        if (input.fixedStep) dt = 1.0 / 60.0;
        acc += dt;
        const double step = 1.0 / core.fps();
        const bool lDown = input.down(Btn::L) || input.down(Btn::ZL);
        const bool rDown = input.down(Btn::R) || input.down(Btn::ZR);
        bool first = true;  // presses count on the first step of a draw only

        for (int steps = 0; acc >= step && steps < 4; ++steps, acc -= step) {
            if (leaving && --leaving == 0) return RewindResult::Cancel;
            if (countdown && --countdown == 0) {
                chapterOut = chapter;
                frameOut = frame;
                return RewindResult::Resume;
            }
            if (!countdown && !leaving && first) {
                if (input.pressed(Btn::Y) && chapter < count - 1) {
                    stopped = paused = !stopped;
                    sfx(stopped ? "SE_SYS_Click.wav" : "SE_SYS_Click_Replay.wav");
                }
                auto moved = [&] {
                    paused = stopped;
                    blink = 0;
                    sfx("SE_SYS_Cursor.wav");
                };
                if (input.pressed(Btn::X)) {
                    if (chapter == count - 1 && chapter != 0) seek(chapter - 1), moved();
                    else if (frame != 0) seek(chapter), moved();
                } else if (lDown && (!lWas || lTimer > 0.35f)) {
                    if (chapter != 0 || frame != 0) {
                        int c = chapter;
                        if (!stopped) {
                            // Playing: at least two seconds back.
                            for (long back = frame; c != 0 && back <= 119; back += len(c)) --c;
                        } else if (frame == 0) {
                            --c;
                        }
                        seek(c);
                        moved();
                        lTimer = 0;
                    }
                } else if (rDown && (!rWas || rTimer > 0.35f)) {
                    if (chapter < count - 1) {
                        seek(chapter + 1);
                        moved();
                        rTimer = 0;
                    }
                }
                if (input.pressed(Btn::Plus)) {
                    countdown = 60;
                    paused = true;
                    sfx("SE_SYS_Count.wav");
                } else if (input.pressed(Btn::B) || input.pressed(Btn::Home)) {
                    leaving = 10;
                    paused = true;
                    sfx("SE_SYS_Cancel.wav");
                }
                lWas = lDown, rWas = rDown;
                first = false;
            }
            if (paused) continue;
            // Play on.
            if (frame < len(chapter)) {
                uint32_t p = rb[chapter].pads[frame++];
                core.setButtons(0, p & 0xffff);
                core.setButtons(1, p >> 16);
                core.runFrame();
                auto& a = core.audio();
                if (audio.gameQueued() < 48000 / 8) {
                    scaled.resize(a.size());
                    for (size_t i = 0; i < a.size(); ++i) scaled[i] = (int16_t)(a[i] * volume);
                    audio.pushGameAudio(scaled.data(), scaled.size() / 2, core.sampleRate());
                }
            } else if (chapter < count - 1) {
                seek(chapter + 1);
                if (chapter == count - 1) paused = true;  // the suspend point: stop there
            }
        }
        if (acc > step * 4) acc = 0;
        if (first) lWas = lDown, rWas = rDown;

        screen.upload(core.frame().data(), core.width(), core.height());
        gfx.beginFrame({0, 0, 0, 1});
        screen.draw(1);
        // Black over all but the 878x672 middle.
        gfx.drawRect(0, 0, 0, 201, kCanvasH, {0, 0, 0, 1});
        gfx.drawRect(0, 1079, 0, 201, kCanvasH, {0, 0, 0, 1});
        gfx.drawRect(0, 201, 0, 878, 24, {0, 0, 0, 1});
        gfx.drawRect(0, 201, 696, 878, 24, {0, 0, 0, 1});

        if (countdown) {
            ui.draw("count_gauge", 129, 95);
            ui.draw("count_bar", 72, 95, 1, (1 - countdown / 60.0f) * 114 / 3, 0);
        } else {
            const float f = 1 / 60.0f;
            lTimer += f, rTimer += f;
            // How far behind the suspend point, mm:ss.cc.
            long pos = frame;
            for (int c = 0; c < chapter; ++c) pos += len(c);
            long cs = std::lround((total - pos) * 100 / 60.0), s = cs / 100;
            auto digit = [&](long d, float x) { ui.draw("num_" + std::to_string(d % 10), x, 83); };
            digit(cs, 1202);
            digit(cs / 10, 1184);
            digit(s % 60, 1160);
            digit(s % 60 / 10, 1142);
            digit(s / 60, 1118);
            digit(s / 600, 1100);
            ui.draw("num_colon", 1130, 83);
            ui.draw("num_dot", 1172, 83);
            // The seek bar: played part, chapter marks, and the arrow under it,
            // blinking while paused.
            float ratio = total ? (float)pos / total : 1;
            ui.draw("seekbar", 1151, 111);
            ui.draw("seekbar_played", 1094, 111, 1, ratio * 114 / 3, 0);
            long cum = 0;
            for (int c = 0; c < count - 1; ++c) {
                ui.draw("seekbar_chapter", 1094 + (float)(int)(-2 + (total ? cum * 114.0f / total : 0)), 111, 1, 1, 0);
                cum += len(c);
            }
            blink += f;
            float arrowA = 1;
            if (!paused || blink >= 1) blink = 0;
            else arrowA = blink < 0.5f ? 1 : 0;
            ui.draw("seekbar_arrow", std::round(1094 + ratio * 114 + 1), 124, arrowA);
            ui.draw("icon_L", 130, 410);
            ui.draw("icon_R", 1150, 410);
            ui.draw(lTimer < 0.1333f ? "arrow_L_on" : "arrow_L_off", 130, 320);
            ui.draw(rTimer < 0.1333f ? "arrow_R_on" : "arrow_R_off", 1150, 320);
            ui.draw("icon_start", 112, 579);
            ui.draw("icon_colon", 157, 579);
            ui.draw("icon_gameStart", 175, 579);
            ui.draw("icon_Y", 133, 621);
            ui.draw("icon_colon", 157, 621);
            ui.draw(stopped || paused ? "icon_play" : "icon_stop", 175, 621);
            ui.draw("icon_B", 133, 663);
            ui.draw("icon_colon", 157, 663);
            ui.draw("icon_back", 175, 663);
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
            if (!rb.empty()) {
                int c = 0;
                long f = 0;
                std::string uiDir = paths.rootfs + "/usr/share/canoe/rollback-ui";
                const float vol = std::clamp(title.volume / 100.0f, 0.0f, 1.0f);
                RewindResult r = rewindScreen(window, gfx, input, audio, core, screen, rb, finalState, uiDir, vol, c, f);
                if (r == RewindResult::Quit) {
                    res.quit = true;
                    return res;
                }
                if (r == RewindResult::Cancel) return res;  // no new suspend point: the menu keeps the old one
                // Play goes on from there: what came after is forgotten.
                if (c < (int)rb.size()) {
                    rb[c].pads.resize(f);
                    rb.resize(f ? c + 1 : c);
                }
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

// clover-snes: the SNES Classic Edition's menu on SDL2.
//
// Runs Nintendo's original clover-ui scripts and assets from an extracted
// SNES Classic firmware (never shipped with this program) on our own engine,
// and plays the built-in games with a libretro SNES core, cycling between the
// two the way the console's clover-mcp does.
#include "clover/runtime.h"
#include "gfx/renderer.h"
#include "mcp/game.h"
#include "mcp/mcp.h"
#include "platform/audio.h"
#include "platform/input.h"

#include <SDL.h>
#include <fstream>
#include <sstream>
#include "script/lua.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace oc;

static void usage() {
    std::printf(
        "clover-snes [options]\n"
        "  --rootfs DIR          extracted SNES Classic firmware root (default: $CLOVER_SNES_ROOTFS\n"
        "                        or " CLOVER_DEFAULT_ROOTFS ")\n"
        "  --data DIR            saves and settings (default ~/.local/share/clover-snes)\n"
        "  --scripts DIR         run the menu from Lua sources in DIR (DIR/scripts/...) instead of\n"
        "                        the firmware's bytecode; required with LuaJIT 2.1 (default for those\n"
        "                        builds: $CLOVER_SNES_SCRIPTS or the decompiled folder next to --rootfs)\n"
        "  --core FILE           libretro SNES core (default " CLOVER_DEFAULT_CORE ")\n"
        "  --fullscreen          start fullscreen (F11 toggles)\n"
        "  --headless            no window and no sound\n"
        "  --prepare-roms        write every game's ROM to the cache (sound samples put back) and quit\n"
        "  --frames N            quit the menu after N frames\n"
        "  --press F:BTN[:N]     hold BTN (a,b,up,down,left,right,plus,minus,home) for N frames from frame F\n"
        "  --shot F:FILE.png     save the canvas at menu frame F (repeatable)\n"
        "In the menu: arrows/Enter/Backspace or a gamepad. In a game: Home (Guide), F1 or\n"
        "Select+Start held for a second is the console's Reset button.\n");
}

struct Press {
    long frame = 0;
    Btn btn = Btn::A;
    long len = 6;
};

static int run(int argc, char** argv) {
#ifdef CLOVER_DEFAULT_DATA
    {
        // No terminal on a console: keep a log beside the saves.
        std::error_code e;
        fs::create_directories(CLOVER_DEFAULT_DATA, e);
        std::string log = std::string(CLOVER_DEFAULT_DATA) + "/log.txt";
        std::fclose(std::fopen(log.c_str(), "w"));  // start fresh each launch
        std::freopen(log.c_str(), "a", stdout);
        std::freopen(log.c_str(), "a", stderr);
        setvbuf(stdout, nullptr, _IONBF, 0);
        setvbuf(stderr, nullptr, _IONBF, 0);
        std::printf("[clover] start\n");
    }
#endif
    mcp::Paths paths;
    std::string recordOut, timelineFile;
    const char* envRoot = std::getenv("CLOVER_SNES_ROOTFS");
    paths.rootfs = envRoot && *envRoot ? envRoot : CLOVER_DEFAULT_ROOTFS;
#ifdef CLOVER_DEFAULT_DATA
    paths.data = CLOVER_DEFAULT_DATA;  // consoles: no $HOME
#else
    const char* home = std::getenv("HOME");
    paths.data = std::string(home ? home : ".") + "/.local/share/clover-snes";
#endif
    std::string corePath = CLOVER_DEFAULT_CORE;
    std::string scriptRoot;
    if (const char* e = std::getenv("CLOVER_SNES_SCRIPTS"); e && *e) scriptRoot = e;
    bool fullscreen = false, prepareRoms = false;
    long maxFrames = -1;
    std::vector<Press> presses;
    std::vector<std::pair<long, std::string>> shots;

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) {
                usage();
                std::exit(1);
            }
            return argv[++i];
        };
        if (a == "--rootfs") paths.rootfs = next();
        else if (a == "--data") paths.data = next();
        else if (a == "--core") corePath = next();
        else if (a == "--scripts") scriptRoot = next();
        else if (a == "--record") recordOut = next();
        else if (a == "--timeline") timelineFile = next();
        else if (a == "--fullscreen") fullscreen = true;
        else if (a == "--prepare-roms") prepareRoms = true;
        else if (a == "--headless") {
            SDL_SetHint(SDL_HINT_VIDEODRIVER, "offscreen");
            SDL_SetHint(SDL_HINT_AUDIODRIVER, "dummy");
        } else if (a == "--frames") maxFrames = std::stol(next());
        else if (a == "--press") {
            std::string v = next();
            size_t c1 = v.find(':'), c2 = v.find(':', c1 + 1);
            Press p;
            p.frame = std::stol(v.substr(0, c1));
            std::string name = v.substr(c1 + 1, c2 == std::string::npos ? std::string::npos : c2 - c1 - 1);
            if (!btnFromName(name.c_str(), p.btn)) return usage(), 1;
            if (c2 != std::string::npos) p.len = std::stol(v.substr(c2 + 1));
            presses.push_back(p);
        } else if (a == "--shot") {
            std::string v = next();
            size_t c = v.find(':');
            shots.push_back({std::stol(v.substr(0, c)), v.substr(c + 1)});
        } else if (a == "-h" || a == "--help") return usage(), 0;
        else return usage(), 1;
    }
    if (std::ifstream uf(paths.rootfs + "/etc/clover/ui"); uf) {
        std::string ui;
        if (uf >> ui && !ui.empty()) paths.ui = ui;
    }
    if (!fs::exists(paths.bootapp() + "/init.json")) {
        std::fprintf(stderr,
                     "No SNES Classic menu at %s.\nPoint --rootfs (or CLOVER_SNES_ROOTFS) at an extracted firmware root.\n",
                     paths.bootapp().c_str());
        return 1;
    }
#if LUAJIT_VERSION_NUM >= 20100
    // LuaJIT 2.1 can't load the firmware's 2.0 bytecode: use sources.
    if (scriptRoot.empty()) scriptRoot = (fs::path(paths.rootfs).parent_path() / "decompiled").string();
    if (!fs::exists(scriptRoot + "/scripts/main.lua")) {
        std::fprintf(stderr, "This build runs Lua sources: no %s/scripts/main.lua (see --scripts).\n",
                     scriptRoot.c_str());
        return 1;
    }
#endif
    if (!scriptRoot.empty()) std::printf("[clover] scripts from %s\n", scriptRoot.c_str());
    std::error_code ec;
    fs::create_directories(paths.persistent(), ec);
    fs::create_directories(paths.volatileDir(), ec);

    SDL_SetHint(SDL_HINT_APP_NAME, "SNES Classic");
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER | SDL_INIT_AUDIO) != 0) {
        std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
#ifdef __SWITCH__
    uint32_t flags = 0;  // the Switch's screen is the window (1280x720 handheld, scaled when docked)
#else
    uint32_t flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI;
#endif
    if (fullscreen) flags |= SDL_WINDOW_FULLSCREEN_DESKTOP;
    SDL_Window* win = SDL_CreateWindow("SNES Classic", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, (int)kCanvasW,
                                       (int)kCanvasH, flags);
    if (!win) {
        std::fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError());
        return 1;
    }
    Renderer gfx;
    if (!gfx.init(win, true)) return 1;
    Input input;
    Audio audio;
    audio.init();

    // --record OUT.mp4 --timeline FILE: render every frame at a fixed 60 fps
    // into ffmpeg, driven by a timeline of "FRAME BUTTON [FRAMES]" lines (and
    // "end FRAME"), counted across the menu and games.
    FILE* recPipe = nullptr;
    FILE* recAudio = nullptr;
    const std::string recVideo = recordOut + ".video.mp4", recRaw = recordOut + ".audio.f32";
#ifndef __SWITCH__
    if (!recordOut.empty()) {
        std::vector<Input::ScriptPress> tl;
        long end = -1;
        std::ifstream tf(timelineFile);
        std::string line;
        while (std::getline(tf, line)) {
            std::istringstream ls(line);
            std::string a, b;
            long n = 6;
            if (!(ls >> a) || a[0] == '#') continue;
            if (a == "end") {
                ls >> end;
                continue;
            }
            ls >> b >> n;
            Btn btn;
            if (!btnFromName(b.c_str(), btn)) {
                std::fprintf(stderr, "timeline: unknown button %s\n", b.c_str());
                return 1;
            }
            tl.push_back({std::stol(a), n, btn});
        }
        input.setScript(std::move(tl), end);
        std::string cmd = "ffmpeg -loglevel error -y -f rawvideo -pix_fmt rgba -s " + std::to_string((int)kCanvasW) +
                          "x" + std::to_string((int)kCanvasH) +
                          " -r 60 -i - -c:v libx264 -preset fast -crf 14 -pix_fmt yuv420p '" + recVideo + "'";
        recPipe = popen(cmd.c_str(), "w");
        gfx.recordTo(recPipe);
        // The sound, in step with the frames.
        recAudio = std::fopen(recRaw.c_str(), "wb");
        audio.recordTo(recAudio);
        gfx.onRecordedFrame([&audio] { audio.recordFrame(); });
    }
#endif

    std::vector<mcp::Title> titles = mcp::scanGames(paths);
    std::printf("[mcp] %zu titles\n", titles.size());
    if (prepareRoms) {
        for (auto& t : titles) std::printf("%s\n", mcp::extractRom(paths, t).c_str());
        return 0;
    }
    mcp::MenuState state;
    bool quit = false;
    long totalFrames = 0;

    while (!quit) {
        // ---- menu
        mcp::writeMenuLua(paths, titles, state);
        clover::BootConfig cfg;
        cfg.bootappDir = paths.bootapp();
        cfg.saveDir = paths.uiSaves();
        cfg.scriptRoot = scriptRoot;
        // As clover-mcp and the clover-ui wrapper pass them: titles, then
        // the wrapper's vars, then the licences (bytecode too: decompiled
        // next to the scripts when the menu runs from sources).
        std::string licenses = scriptRoot.empty() ? paths.rootfs + "/usr/share/legal/licenses.lua"
                                                  : scriptRoot + "/legal/licenses.lua";
        cfg.scriptFiles = {paths.menuLua(), paths.varsLua(), licenses};
        cfg.pathMap = {{"/var/lib/clover/profiles/0/", paths.persistent()},
                       {"/var/cache/clover/", paths.data + "/cache/"}};
        mcp::readDefaultLanguage(paths, cfg.language, cfg.region);
        mcp::readLanguage(paths, cfg.language, cfg.region);

        auto rt = std::make_unique<clover::Runtime>(gfx, input, audio);
        if (!rt->boot(cfg)) return 1;

        Uint64 last = SDL_GetPerformanceCounter();
        const double freq = (double)SDL_GetPerformanceFrequency();
        long frame = 0;
        while (!rt->exitRequested()) {
            SDL_Event e;
            while (SDL_PollEvent(&e)) {
                input.handleEvent(e);
                if (e.type == SDL_QUIT) quit = true;
                if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_F11) {
                    bool fsOn = SDL_GetWindowFlags(win) & SDL_WINDOW_FULLSCREEN_DESKTOP;
                    SDL_SetWindowFullscreen(win, fsOn ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP);
                }
            }
            if (quit) break;
            uint32_t inj = 0;
            for (auto& p : presses)
                if (totalFrames >= p.frame && totalFrames < p.frame + p.len) inj |= 1u << (int)p.btn;
            input.setInjected(inj);
            input.poll();

            Uint64 now = SDL_GetPerformanceCounter();
            double dt = std::min(0.1, (now - last) / freq);
            last = now;
            if (maxFrames >= 0 || !shots.empty() || input.fixedStep) dt = 1.0 / 60.0;  // deterministic scripted runs
            if (input.scriptDone()) quit = true;
            rt->update(dt);

            gfx.beginFrame({0, 0, 0, 1});
            rt->render();
            for (auto& s : shots)
                if (s.first == totalFrames) gfx.captureNextFrame(s.second);
            gfx.endFrame();
            ++frame;
            ++totalFrames;
            if (maxFrames >= 0 && totalFrames >= maxFrames) quit = true;
        }
        rt.reset();
        if (quit) break;

        // ---- what the menu asked for
        mcp::Command cmd = mcp::readCommand(paths);
        std::printf("[mcp] command '%s' %s\n", cmd.type.c_str(), cmd.code.c_str());
        if (cmd.type == "factory-reset") {
            fs::remove_all(paths.data + "/profiles", ec);
            fs::remove_all(paths.volatileDir(), ec);
            fs::create_directories(paths.persistent(), ec);
            fs::create_directories(paths.volatileDir(), ec);
            state = {};
            continue;
        }
        const mcp::Title* title = nullptr;
        for (auto& t : titles)
            if (t.code == cmd.code) title = &t;
        if (!title) break;  // plain Application.exit(): power off

        mcp::GameResult r = mcp::runGame(win, gfx, input, audio, paths, *title, cmd, corePath);
        if (r.quit) break;
        state.previousCommand = cmd.type;
        state.returnCode = r.returnCode;
        state.focusTitle = cmd.code;
        state.lastShutdownReason = "normal";
    }

    audio.shutdown();
    input.shutdown();
    gfx.shutdown();
    SDL_DestroyWindow(win);
#ifndef __SWITCH__
    if (recPipe) {
        gfx.recordTo(nullptr), pclose(recPipe);
        std::fclose(recAudio);
        std::string mux = "ffmpeg -loglevel error -y -i '" + recVideo + "' -f f32le -ar 48000 -ac 2 -i '" + recRaw +
                          "' -c:v copy -c:a aac -b:a 192k -shortest '" + recordOut + "'";
        if (std::system(mux.c_str()) == 0) std::remove(recVideo.c_str()), std::remove(recRaw.c_str());
    }
#endif
    SDL_Quit();
    return 0;
}

int main(int argc, char** argv) {
    try {
        return run(argc, argv);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "[clover] fatal: %s\n", e.what());
    }
    return 1;
}

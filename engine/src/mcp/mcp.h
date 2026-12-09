#pragma once
// Our stand-in for clover-mcp, the NES Classic's master control program.
// The menu and the games never run at the same time: MCP writes menu.lua
// (titles_list and a few globals) and starts the menu; the menu writes a
// command file and exits; MCP runs the game it asked for, then starts the
// menu again with the result.
#include <string>
#include <vector>

namespace oc::mcp {

struct Paths {
    std::string rootfs;       // extracted firmware root (has usr/share/ui/<ui>)
    std::string data;         // ~/.local/share/clover-snes
    std::string ui = "snes-usa";  // from etc/clover/ui
    std::string bootapp() const { return rootfs + "/usr/share/ui/" + ui; }
    std::string gamesFolder() const { return rootfs + "/usr/share/games"; }
    std::string backgrounds() const { return rootfs + "/usr/share/backgrounds"; }
    std::string persistent() const { return data + "/profiles/0/"; }  // trailing slash: scripts append
    std::string volatileDir() const { return data + "/cache/volatile/"; }
    std::string romCache() const { return data + "/cache/roms"; }
    std::string varsLua() const { return data + "/cache/menu.vars.lua"; }
    std::string commandFile() const { return data + "/cache/command"; }
    std::string languageFile() const { return data + "/profiles/0/lang.txt"; }
    std::string shutdownFile() const { return data + "/profiles/0/shutdown.txt"; }
    std::string menuLua() const { return data + "/cache/menu.titles.lua"; }
    std::string uiSaves() const { return data + "/profiles/0/ui"; }
    std::string systemDir() const { return data + "/system"; }
};

struct Title {
    std::string code, name, dir, rom;  // rom: the .sfrom
    int players = 1, simultaneous = 0, saveCount = 0, testId = 0, myplayDemoTime = 0, volume = 100;
    std::string releaseDate, sortTitle, sortPublisher, copyright, testStatus;
};

std::vector<Title> scanGames(const Paths& p);

struct MenuState {
    std::string previousCommand;   // "" on a fresh start
    int returnCode = 0;            // TITLE_RETURN_CODE
    std::string focusTitle;        // FOCUS_TITLE
    std::string lastShutdownReason = "normal";
};

// Writes menu.titles.lua and menu.vars.lua for the next menu run.
bool writeMenuLua(const Paths& p, const std::vector<Title>& titles, const MenuState& st);

// The menu's command file: "key=value" lines (mcp.write_command).
struct Command {
    std::string type;          // start-game | resume-game | super-play | factory-reset | "" (quit)
    std::string code;          // title_id
    std::string displayMode = "keep-aspect-ratio";
    std::string stateIn;       // load_suspendpoint_filename (super-play: the demo's .state)
    std::string stateOut;      // save_suspendpoint_filename
    std::string rollbackMode;  // "", record, replay
    std::string rollbackIn;    // load_rollbackdata_path
    std::string rollbackOut;   // save_rollbackdata_path
    std::string timeIn, timeOut;  // load/save_time_filename
    std::string screenshot;    // screenshot_filename
    std::string decorative;    // decorative_filename (frame path prefix)
    std::string inputs;        // keyinput_filename
    std::string sram;          // sram_filename
    std::string rawOptions;
};

// Extracts the SNES ROM from a title's .sfrom into the ROM cache; returns its path.
std::string extractRom(const Paths& p, const Title& t);

// Reads and removes the command file.
Command readCommand(const Paths& p);

// Locale saved by the menu ("en_USA"): language and PLATFORM_REGION_*.
void readLanguage(const Paths& p, std::string& language, int& region);
// The firmware's default (etc/clover/LANGUAGE, e.g. "en_USA").
void readDefaultLanguage(const Paths& p, std::string& language, int& region);

}  // namespace oc::mcp

#pragma once
// Plays one title (our canoe): runs the SNES core until the player presses
// Reset (Home/Guide, F1, or Select+Start held), then writes the suspend point
// the menu turns into the floating card: rollback data, screenshot and play
// time. In "replay" mode it first shows the rewind screen over the recorded
// rollback, and the game carries on from wherever the player picks.
#include "gfx/renderer.h"
#include "mcp/mcp.h"
#include "platform/audio.h"
#include "platform/input.h"

#include <SDL.h>

#include <string>

namespace oc::mcp {

struct GameResult {
    int returnCode = 0;  // TITLE_RETURN_CODE: 0 ok, -3 suspend point broken, else crash
    bool quit = false;   // the window was closed
};

GameResult runGame(SDL_Window* window, Renderer& gfx, Input& input, Audio& audio, const Paths& paths,
                   const Title& title, const Command& cmd, const std::string& corePath);

}  // namespace oc::mcp

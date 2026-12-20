// phone_bridge.hpp  --  Localhost HTTP bridge (127.0.0.1:47619) for the in-game phone app.
//
// Runs inside gta6-custom-radio.asi so it starts and stops with the game, needs no external
// process or console window, and routes all playback through the plugin's native game_sound engine.
#pragma once

#include <string>
#include <vector>

namespace fm {

using LogFn = void (*)(const char* fmt, ...);

struct PhoneCmd {
    std::string type;    // "toggle", "next", "prev", "shuffle", "repeat", "volume", "station", "play"
    std::string id;      // 11-char YouTube video id (for "play")
    std::string title;   // optional song title (for "play")
    std::string artist;  // optional artist name (for "play")
    double duration = 0; // optional seconds (for "play")
    int value = 0;       // delta for "volume", index for "station"
    bool absolute = false; // true when "volume" passed ?v=<0..100> instead of ?d=<delta>
};

void phone_bridge_start(LogFn log, int port = 47619);
void phone_bridge_stop();
void phone_bridge_set_state(const std::string& json);
void phone_bridge_set_stations(const std::string& json);
std::vector<PhoneCmd> phone_bridge_pop_cmds();

// Escapes a UTF-8 string for inclusion inside JSON double quotes.
std::string phone_json_escape(const std::string& s);

} // namespace fm

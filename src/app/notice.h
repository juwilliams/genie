#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace genie {

// One message for the notification tray: what the game's scripts show with
// the Dialog primitive's "TNS" (text notification) types, and the tips and
// news the game itself posts.
struct Notice {
    // The game's notification layouts (ui.package 0x8C354A82), by the TNS
    // style a script asks for.
    enum class Style {
        Sim,          // a Sim speaking: their portrait on the left, a pale blue speech bubble
        System,       // the game speaking about something: the "i" icon, a yellow bubble
        SystemDialog, // the same with two buttons under it (Learn More, Ignore)
    };
    Style style = Style::System;
    std::string text;
    // A Sim's head shot (RGBA, top row first): the speaker's portrait for
    // Sim, the picture at the bubble's right for System (the Sim it's about).
    int portrait_width = 0, portrait_height = 0;
    std::shared_ptr<const std::vector<uint8_t>> portrait;
    // SystemDialog's buttons; empty ones take the layout's own captions.
    std::string button1, button2;
    // Or the Sim's character file, for the HUD to find the head shot in.
    std::filesystem::path character;
    // Seconds before it goes by itself; 0 waits for the player to close it.
    double timeout = 0;
    // A script's own number for it (the TNS id it put in a temp), so it can
    // later take it down again; 0 for none.
    int script_id = 0;
};

} // namespace genie

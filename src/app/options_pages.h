#pragma once

#include "core/config.h"
#include "ui/ui_view.h"

#include <cstdint>
#include <string>

namespace genie {

// The game's Options pages, shared by the live mode and neighborhood control
// panels: which page each of the options panel's buttons opens, and how the
// page's controls read and write the settings in Config (volumes, and
// Config::options by name).
//
// A page's radio groups are found from its layout: each element holding two
// or more radio buttons is one setting, named for the page and the group
// (e.g. "graphics.Lighting", or "edgeScrolling" from the game's own
// "radio:edgeScrolling:bool:0:1"), its value the index of the picked choice.
// Sliders on the Audio page are the volumes; the others are kept by name.
namespace options_pages {

// Graphics, Audio, Game, Camera and Credits: the page a button of the options
// panel opens, or 0.
uint32_t page_for_button(uint32_t button);

// Puts the page's controls where the settings are (or the game's defaults).
void show(ui::View& page, uint32_t page_id, const Config& config);

// A click on the page. Returns true when a setting changed (to be applied
// and saved).
bool click(ui::View& page, uint32_t page_id, const ui::Element& clicked, Config& config);

// The setting names genie acts on.
inline constexpr const char* kLighting = "graphics.Lighting";       // 0 low, 1 medium, 2 high
inline constexpr const char* kShadows = "graphics.Shadows";         // 0 off, 1 medium, 2 high
inline constexpr const char* kEdgeScrolling = "edgeScrolling";      // 0 off, 1 on
inline constexpr const char* kMuteVoices = "audio.muteVoices";      // 1 muted
inline constexpr const char* kMuteEffects = "audio.muteEffects";
inline constexpr const char* kMuteMusic = "audio.muteMusic";
inline constexpr const char* kMuteAmbience = "audio.muteAmbience";

// The game's default for a setting that hasn't been chosen.
int default_value(const std::string& name);
inline int value(const Config& config, const std::string& name) { return config.option(name, default_value(name)); }

} // namespace options_pages
} // namespace genie

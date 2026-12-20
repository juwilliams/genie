#pragma once

#include "content/music_titles.h"
#include "core/config.h"
#include "ui/ui_view.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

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
inline constexpr const char* kReflections = "graphics.Reflections"; // 0 off, 1 on
inline constexpr const char* kEdgeScrolling = "edgeScrolling";      // 0 off, 1 on
inline constexpr const char* kUiScale = "graphics.uiScale";         // percent, 75 to 200
inline constexpr const char* kMuteVoices = "audio.muteVoices";      // 1 muted
inline constexpr const char* kMuteEffects = "audio.muteEffects";
inline constexpr const char* kMuteMusic = "audio.muteMusic";
inline constexpr const char* kMuteAmbience = "audio.muteAmbience";

// Where a page goes over the options panel drawn at (panel_x, panel_y): the
// page's lower left block takes the place of the panel's right end (0xA100,
// hidden while a page is open), their bottoms level. Draw the page first,
// then the panel, so the panel's buttons sit on the block.
void attach(ui::View& panel, float panel_x, float panel_y, ui::View* page, float& page_x, float& page_y);
inline constexpr const char* kAudioQuality = "audio.quality";       // 1 low, 2 medium, 3 high

// The Audio page's music: the game's music lists (the stereo's stations and
// each screen's music), with a tick for each song that may play, and what
// plays a song whose name is clicked. Without lists the page shows none.
void set_music(const std::vector<MusicList>* lists, std::function<void(const ResourceKey&)> preview);
// Whether a song of a list may play (the Audio page's tick).
bool track_enabled(const Config& config, uint32_t list, const ResourceKey& track);
// The Audio Quality slider's level, 1..3.
int audio_quality(const Config& config);

// The game's default for a setting that hasn't been chosen.
int default_value(const std::string& name);
inline int value(const Config& config, const std::string& name) { return config.option(name, default_value(name)); }

// How much larger the in-game panels draw, from the Graphics page's UI
// Scale slider: 1 is the game's own size.
float ui_scale(const Config& config);

} // namespace options_pages
} // namespace genie

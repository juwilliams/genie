#pragma once

#include "content/resource_index.h"
#include "content/resource_key.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace genie {

// The game's music lists (TSData/Res/Text/MusicTitles.package): each list is
// a STR# naming the list (entry 0) and its songs (entries 1..), beside a
// playlist resource (type 0, group 0xCDC1A21A, the same instance) holding a
// count and then that many (instance, instance high) pairs: the list's own
// id first, then each song's Audio resource. A song left out of the game
// has a zero pair.
//
// The Audio options page lists these: the stereo's stations, and the music
// of Buy mode, Build mode, the neighborhood and Create a Family.
struct MusicTrack {
    std::string title;
    ResourceKey key; // the song's Audio resource
};

struct MusicList {
    uint32_t instance = 0; // of its STR# and playlist
    std::string name;
    std::vector<MusicTrack> tracks;
};

namespace music_lists {
inline constexpr uint32_t kPlaylistGroup = 0xCDC1A21A;
// The screens' own lists; every other list but the splash and credits
// music is a stereo station.
inline constexpr uint32_t kBuy = 0x772B, kBuild = 0x6C7A, kNeighborhood = 0x524B, kCreateAFamily = 0x1C7F;
inline constexpr uint32_t kSplash = 0x7FC2, kCredits = 0x77D1;
bool is_station(uint32_t instance);
} // namespace music_lists

// A playlist resource's (instance, instance high) pairs, the list's own first.
std::vector<std::pair<uint32_t, uint32_t>> parse_music_playlist(std::span<const uint8_t> data);

// Every music list the installed packs have, stations sorted by name, each
// song found among the indexed Audio resources (songs that aren't are left out).
std::vector<MusicList> load_music_lists(const ResourceIndex& resources, uint8_t language = 1);

// The setting that turns a song off on the Audio page ("audio.music.<list>.<song>").
std::string music_track_setting(uint32_t list, const ResourceKey& track);

} // namespace genie

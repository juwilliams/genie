#include "content/music_titles.h"

#include "content/audio.h"
#include "content/string_table.h"
#include "core/log.h"

#include <algorithm>
#include <cstring>
#include <format>
#include <unordered_map>

namespace genie {

bool music_lists::is_station(uint32_t instance)
{
    switch (instance) {
    case kBuy:
    case kBuild:
    case kNeighborhood:
    case kCreateAFamily:
    case kSplash:
    case kCredits: return false;
    default: return true;
    }
}

std::vector<std::pair<uint32_t, uint32_t>> parse_music_playlist(std::span<const uint8_t> data)
{
    std::vector<std::pair<uint32_t, uint32_t>> out;
    auto u32 = [&](size_t at) {
        uint32_t v = 0;
        std::memcpy(&v, data.data() + at, 4);
        return v;
    };
    if (data.size() < 4) return out;
    const size_t count = std::min<size_t>(u32(0), (data.size() - 4) / 8);
    for (size_t i = 0; i < count; ++i) out.emplace_back(u32(4 + i * 8), u32(8 + i * 8));
    return out;
}

std::vector<MusicList> load_music_lists(const ResourceIndex& resources, uint8_t language)
{
    std::vector<MusicList> out;
    // Songs by their instance pair (the playlists don't give the group).
    std::unordered_map<uint64_t, ResourceKey> audio;
    for (const ResourceKey& k : resources.keys_of_type(type_ids::Audio))
        audio.emplace((static_cast<uint64_t>(k.instance) << 32) | k.instance_high, k);

    for (const ResourceKey& key : resources.keys_of_type(type_ids::UIScript)) {
        if (key.group != music_lists::kPlaylistGroup) continue;
        std::string error;
        auto data = resources.read(key, error);
        if (!data) continue;
        const auto pairs = parse_music_playlist(*data);
        if (pairs.empty()) continue;
        std::optional<StringTable> titles;
        if (auto text = resources.read(ResourceKey{type_ids::TextList, 0xFFFFFFFF, key.instance, 0}, error))
            titles = StringTable::parse(*text, error);
        MusicList list;
        list.instance = key.instance;
        if (titles) list.name = titles->get(0, language).value_or("");
        if (list.name.empty()) list.name = std::format("{:04X}", key.instance);
        for (size_t i = 1; i < pairs.size(); ++i) {
            const auto [instance, high] = pairs[i];
            if (!instance && !high) continue;
            auto it = audio.find((static_cast<uint64_t>(instance) << 32) | high);
            if (it == audio.end()) continue;
            std::string title = titles ? titles->get(i, language).value_or("") : "";
            if (title.empty()) title = std::format("{} {}", list.name, i);
            list.tracks.push_back({std::move(title), it->second});
        }
        if (!list.tracks.empty()) out.push_back(std::move(list));
    }
    std::sort(out.begin(), out.end(), [](const MusicList& a, const MusicList& b) {
        const bool sa = music_lists::is_station(a.instance), sb = music_lists::is_station(b.instance);
        if (sa != sb) return !sa;
        return sa ? a.name < b.name : a.instance < b.instance;
    });
    log::info("Music: {} list(s) from the music titles", out.size());
    return out;
}

std::string music_track_setting(uint32_t list, const ResourceKey& track)
{
    return std::format("audio.music.{:04x}.{:08x}{:08x}", list, track.instance_high, track.instance);
}

} // namespace genie

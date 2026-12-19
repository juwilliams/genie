#pragma once

#include "content/resource_index.h"
#include "content/resource_key.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace genie {

namespace type_ids {
inline constexpr uint32_t Audio = 0x2026960B;        // a sound: Maxis XA, MP3, WAV, or a text score
inline constexpr uint32_t SoundHitList = 0x7B1ACFCD; // a sound event's clips (one is picked at random)
inline constexpr uint32_t SoundTrack = 0x0B9EB87E;   // a sound event's settings (an XML property set)
} // namespace type_ids

// Decoded sound: interleaved 16-bit samples.
struct PcmSound {
    int rate = 0;
    int channels = 0;
    std::vector<int16_t> samples;
    size_t frames() const { return channels > 0 ? samples.size() / static_cast<size_t>(channels) : 0; }
};

// Maxis XA: a 24-byte header ("XA", the decoded size, a WAVEFORMATEX), then
// EA XA ADPCM blocks of 15 bytes a channel, each 28 samples.
std::optional<PcmSound> decode_xa(std::span<const uint8_t> data, std::string& error);
// MPEG audio (the radio stations and some music).
std::optional<PcmSound> decode_mp3(std::span<const uint8_t> data, std::string& error);
// RIFF WAVE with 16-bit or 8-bit PCM.
std::optional<PcmSound> decode_wav(std::span<const uint8_t> data, std::string& error);
// Whichever of the above the data is.
std::optional<PcmSound> decode_audio(std::span<const uint8_t> data, std::string& error);

// A hit list: a version word, a count, then each clip's 64-bit instance
// (low word, high word) as the audio resources are keyed.
std::optional<std::vector<std::pair<uint32_t, uint32_t>>> parse_hit_list(std::span<const uint8_t> data, std::string& error);

// A sound track's settings name the event whose clips it plays (key
// 0xFF3C2160): itself, or another event ("nh_water_lp" plays "water_lp").
std::optional<uint32_t> sound_track_event(std::span<const uint8_t> data);

// Finds the game's sounds: a sound event (as UI scripts and objects name it,
// by instance) through its hit list to the audio clips, wherever they are.
class SoundLibrary {
public:
    explicit SoundLibrary(const ResourceIndex& resources) : m_resources(resources) {}
    // The audio resources a sound event can play; empty if it isn't known.
    std::vector<ResourceKey> clips(uint32_t event_instance);
    // The audio resource with this 64-bit instance, whatever its group.
    std::optional<ResourceKey> audio(uint32_t instance, uint32_t instance_high);
    // The audio resource a name hashes to ("nbird1"), whatever its group.
    std::optional<ResourceKey> named_audio(std::string_view name);
    size_t audio_count();

private:
    void index();
    const ResourceIndex& m_resources;
    bool m_indexed = false;
    std::unordered_map<uint64_t, ResourceKey> m_audio;     // by instance_high << 32 | instance
    std::unordered_map<uint32_t, ResourceKey> m_hit_lists; // by instance
    std::unordered_map<uint32_t, ResourceKey> m_tracks;    // by instance
};

} // namespace genie

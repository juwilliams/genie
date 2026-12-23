#pragma once

#include "app/ambience.h"
#include "content/audio.h"
#include "content/music_titles.h"
#include "content/resource_index.h"
#include "platform/audio_mixer.h"

#include <chrono>
#include <filesystem>
#include <functional>
#include <future>
#include <list>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

namespace genie {

// The game's sound, played through the mixer: sound events (UI clicks, object
// and animation sounds) resolved through their hit lists, music picked
// from the game's own music packages for the screen being shown, and the
// game's ambience (birds, wind, crickets, water) for what the camera sees.
class SoundSystem {
public:
    enum class Music { None, MainMenu, Neighborhood, CreateASim, Buy, Build };

    SoundSystem(const ResourceIndex& resources, std::filesystem::path sound_folder);
    ~SoundSystem();

    bool open(std::string& error);
    AudioMixer& mixer() { return m_mixer; }

    // Plays one of a sound event's clips (chosen at random); returns the voice id, or 0.
    int play_event(uint32_t event_instance, AudioMixer::Bus bus = AudioMixer::Bus::Effects,
        float volume = 1.0f, float pan = 0.0f, bool loop = false);
    int play_clip(const ResourceKey& key, AudioMixer::Bus bus, float volume = 1.0f, float pan = 0.0f, bool loop = false,
        float pitch = 1.0f);
    bool has_event(uint32_t event_instance);
    // Plays a sound by the name an animation or script gives it. Many have
    // no sound event of their own name but variants the game picks among:
    // "piano_play_music" plays one of "piano_play_music_a" to "_k", a
    // dining chair's "chair_din_sit" is "chair_din_sit_wood" (or _cloth,
    // _metal for what it's made of), a toddler's "vox_..P" is "vox_..P_p".
    // The piano's pieces go by skill: with a level (0 to 10, the player's
    // skill), the piece for it plays, and keeps playing until it's stopped.
    // Returns the voice id, or 0.
    int play_named(const std::string& name, AudioMixer::Bus bus = AudioMixer::Bus::Effects, float volume = 1.0f,
        float pan = 0.0f, bool loop = false, int level = -1);
    // The sound events a name stands for (see play_named); empty if none.
    const std::vector<uint32_t>& named_events(const std::string& name);
    SoundLibrary& library() { return m_library; }

    // What the camera hears, for the ambience; Where::None silences it.
    void set_ambience(const AmbienceScene& scene) { m_scene = scene; }
    AmbiencePlayer& ambience() { return m_ambience; }

    // Switches the music to suit a screen; tracks decode in the background.
    void set_music(Music music);
    Music music() const { return m_music; }

    // The game's music lists (stations and each screen's music), read once.
    const std::vector<MusicList>& music_lists();
    // Which songs may play (the Audio page's ticks); by default all of them.
    // Call again after the ticks change: a song turned off stops.
    using TrackFilter = std::function<bool(uint32_t list, const ResourceKey& track)>;
    void set_track_filter(TrackFilter filter);
    // Plays one song now (the Audio page's list), then the screen's music carries on.
    void preview(const ResourceKey& track);
    // Call once a frame: starts decoded music, moves to the next track and
    // plays the ambience.
    void update();

    size_t cached_clips() const { return m_cache.size(); }

private:
    struct Track {
        std::filesystem::path package;
        ResourceKey key;
    };
    std::shared_ptr<const PcmSound> load(const ResourceKey& key);
    std::vector<Track> tracks_for(Music music);
    void rebuild_playlist();
    void start_next_track();

    const ResourceIndex& m_resources;
    std::filesystem::path m_sound_folder;
    AudioMixer m_mixer;
    SoundLibrary m_library;
    std::mt19937 m_rng{std::random_device{}()};
    std::unordered_map<std::string, std::vector<uint32_t>> m_named; // play_named's lookups, by lowercase name

    // Decoded effect clips, least recently used last.
    std::list<std::pair<ResourceKey, std::shared_ptr<const PcmSound>>> m_lru;
    std::unordered_map<ResourceKey, decltype(m_lru)::iterator, ResourceKeyHash> m_cache;
    size_t m_cache_bytes = 0;

    Music m_music = Music::None;
    std::vector<Track> m_playlist;
    std::optional<std::vector<MusicList>> m_lists;
    TrackFilter m_filter;
    ResourceKey m_current_track{};        // the song playing (or being decoded)
    bool m_previewing = false;                  // m_current_track is a preview
    std::optional<ResourceKey> m_preview_request; // to decode once the decode under way is done
    size_t m_next_track = 0;
    bool m_loop_single = false;
    std::future<std::shared_ptr<const PcmSound>> m_pending;
    bool m_music_started = false;
    int m_generation = 0;         // bumped on every music change
    int m_pending_generation = 0; // the generation the pending decode belongs to

    AmbiencePlayer m_ambience{*this, m_resources};
    AmbienceScene m_scene;
    AmbienceScene::Where m_ambience_where = AmbienceScene::Where::None;
    std::chrono::steady_clock::time_point m_last_update{};
    double m_ambience_log = 0;
};

} // namespace genie

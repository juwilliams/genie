#include "app/sound_system.h"

#include "content/dbpf.h"
#include "content/hash.h"
#include "core/log.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <string_view>

namespace genie {

namespace {
constexpr size_t kCacheLimit = 96u * 1024u * 1024u; // decoded effect clips kept in memory

const char* music_package(SoundSystem::Music m)
{
    switch (m) {
    case SoundSystem::Music::MainMenu: return "Splash.package";
    case SoundSystem::Music::Neighborhood: return "Neighborhood.package";
    case SoundSystem::Music::CreateASim: return "CAS.package";
    case SoundSystem::Music::Buy: return "Buy.package";
    case SoundSystem::Music::Build: return "Build.package";
    case SoundSystem::Music::None: break;
    }
    return nullptr;
}

std::shared_ptr<const PcmSound> decode_track(std::filesystem::path package, ResourceKey key)
{
    std::string error;
    auto pkg = DbpfPackage::open(package, error);
    if (!pkg) {
        log::warn("Music: {}", error);
        return nullptr;
    }
    const DbpfEntry* e = pkg->find(key);
    if (!e) return nullptr;
    auto data = pkg->read(*e, error);
    if (!data) {
        log::warn("Music {}: {}", key, error);
        return nullptr;
    }
    auto pcm = decode_audio(*data, error);
    if (!pcm) {
        log::warn("Music {}: {}", key, error);
        return nullptr;
    }
    return std::make_shared<const PcmSound>(std::move(*pcm));
}
} // namespace

SoundSystem::SoundSystem(const ResourceIndex& resources, std::filesystem::path sound_folder)
    : m_resources(resources), m_sound_folder(std::move(sound_folder)), m_library(resources)
{
}

SoundSystem::~SoundSystem()
{
    if (m_pending.valid()) m_pending.wait();
    m_mixer.close();
}

bool SoundSystem::open(std::string& error)
{
    return m_mixer.open(error);
}

std::shared_ptr<const PcmSound> SoundSystem::load(const ResourceKey& key)
{
    if (auto it = m_cache.find(key); it != m_cache.end()) {
        m_lru.splice(m_lru.begin(), m_lru, it->second);
        return it->second->second;
    }
    std::string error;
    auto data = m_resources.read(key, error);
    if (!data) {
        log::debug("Sound {}: {}", key, error);
        return nullptr;
    }
    auto pcm = decode_audio(*data, error);
    if (!pcm) {
        log::debug("Sound {}: {}", key, error);
        return nullptr;
    }
    auto sound = std::make_shared<const PcmSound>(std::move(*pcm));
    m_lru.emplace_front(key, sound);
    m_cache[key] = m_lru.begin();
    m_cache_bytes += sound->samples.size() * sizeof(int16_t);
    while (m_cache_bytes > kCacheLimit && m_lru.size() > 1) {
        auto& last = m_lru.back();
        m_cache_bytes -= last.second->samples.size() * sizeof(int16_t);
        m_cache.erase(last.first);
        m_lru.pop_back();
    }
    return sound;
}

bool SoundSystem::has_event(uint32_t event_instance)
{
    return !m_library.clips(event_instance).empty();
}

const std::vector<uint32_t>& SoundSystem::named_events(const std::string& name)
{
    std::string key = name;
    for (char& c : key) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (auto it = m_named.find(key); it != m_named.end()) return it->second;
    std::vector<uint32_t> events;
    const auto found = [&](const std::string& n) {
        const uint32_t e = instance_hash(n);
        return has_event(e) || m_library.audio(e, 0) ? std::optional<uint32_t>(e) : std::nullopt;
    };
    // A voice named for the Sim who speaks ("vox_..A_afb": an adult woman's
    // second voice) falls back to the first voice, then to the bare name.
    const bool child = key.size() > 3 && key.ends_with("_ca") && key.starts_with("vox"); // children have one voice
    const bool voiced = key.size() > 5 && key[key.size() - 5] == '_' && std::string_view("bpctae").find(key[key.size() - 4]) != std::string_view::npos
        && (key[key.size() - 3] == 'm' || key[key.size() - 3] == 'f') && key.starts_with("vox");
    if (auto e = found(key)) {
        events.push_back(*e);
    } else if (child) {
        events = named_events(key.substr(0, key.size() - 3));
    } else if (voiced) {
        if (key.back() != 'a') {
            if (auto e = found(key.substr(0, key.size() - 1) + "a")) events.push_back(*e);
        }
        if (events.empty()) events = named_events(key.substr(0, key.size() - 5));
    } else {
        // Variants the game picks among: _a, _b, ... (at random, or by skill).
        // Both _a and _b, as a lone "_a" is as likely another sound's name.
        for (char c = 'a'; c <= 'z'; ++c) {
            auto e = found(key + "_" + c);
            if (!e) break;
            events.push_back(*e);
        }
        if (events.size() < 2) events.clear();
        // What the object is made of (a chair creaks as wood, rustles as cloth).
        for (const char* material : {"wood", "cloth", "metal"}) {
            if (!events.empty()) break;
            if (auto e = found(key + "_" + material)) events.push_back(*e);
        }
        // A baby's or toddler's voice: its age letter again ("vox_..P_p").
        if (events.empty() && !key.empty()) {
            if (auto e = found(key + "_" + key.back())) events.push_back(*e);
        }
        if (events.empty()) log::debug("No sound for {}", name);
    }
    return m_named.emplace(std::move(key), std::move(events)).first->second;
}

int SoundSystem::play_named(const std::string& name, AudioMixer::Bus bus, float volume, float pan, bool loop, int level)
{
    const auto& events = named_events(name);
    if (events.empty()) return 0;
    if (level >= 0 && events.size() > 1) {
        // The piece for the player's level (a for a beginner, k for a master),
        // played on until the script stops it or the level changes.
        const size_t at = std::min(static_cast<size_t>(level), events.size() - 1);
        return play_event(events[at], bus, volume, pan, true);
    }
    // Sims' voices go on the voice bus (the options' voice volume and mute).
    if (bus == AudioMixer::Bus::Effects && name.size() > 3 && std::tolower(static_cast<unsigned char>(name[0])) == 'v'
        && std::tolower(static_cast<unsigned char>(name[1])) == 'o' && std::tolower(static_cast<unsigned char>(name[2])) == 'x') {
        bus = AudioMixer::Bus::Voice;
    }
    std::uniform_int_distribution<size_t> pick(0, events.size() - 1);
    return play_event(events[pick(m_rng)], bus, volume, pan, loop);
}

int SoundSystem::play_clip(const ResourceKey& key, AudioMixer::Bus bus, float volume, float pan, bool loop, float pitch)
{
    if (!m_mixer.is_open()) return 0; // nothing would ever mix (and so end) it
    auto sound = load(key);
    if (!sound) return 0;
    return m_mixer.play(std::move(sound), bus, volume, loop, pan, pitch);
}

int SoundSystem::play_event(uint32_t event_instance, AudioMixer::Bus bus, float volume, float pan, bool loop)
{
    auto clips = m_library.clips(event_instance);
    if (clips.empty()) {
        // Some events name a clip directly rather than through a hit list.
        if (auto k = m_library.audio(event_instance, 0)) clips.push_back(*k);
    }
    if (clips.empty()) {
        log::debug("No sound for event {:08X}", event_instance);
        return 0;
    }
    log::debug("Sound event {:08X}: {} clip(s)", event_instance, clips.size());
    std::uniform_int_distribution<size_t> pick(0, clips.size() - 1);
    return play_clip(clips[pick(m_rng)], bus, volume, pan, loop);
}

const std::vector<MusicList>& SoundSystem::music_lists()
{
    if (!m_lists) m_lists = load_music_lists(m_resources);
    return *m_lists;
}

std::vector<SoundSystem::Track> SoundSystem::tracks_for(Music music)
{
    std::vector<Track> out;
    // The screens' music as the game lists it, less the songs turned off on the Audio page.
    uint32_t list = 0;
    switch (music) {
    case Music::Neighborhood: list = music_lists::kNeighborhood; break;
    case Music::CreateASim: list = music_lists::kCreateAFamily; break;
    case Music::Buy: list = music_lists::kBuy; break;
    case Music::Build: list = music_lists::kBuild; break;
    default: break;
    }
    if (list) {
        for (const MusicList& l : music_lists()) {
            if (l.instance != list) continue;
            for (const MusicTrack& t : l.tracks) {
                if (m_filter && !m_filter(list, t.key)) continue;
                if (auto at = m_resources.find(t.key); at && at->package) out.push_back({at->package->path(), t.key});
            }
            return out;
        }
    }
    const char* name = music_package(music);
    if (!name) return out;
    const auto path = m_sound_folder / name;
    std::string error;
    auto pkg = DbpfPackage::open(path, error);
    if (!pkg) {
        log::info("No music for this screen ({})", error);
        return out;
    }
    for (const auto& e : pkg->entries())
        if (e.key.type == type_ids::Audio) out.push_back({path, e.key});
    return out;
}

void SoundSystem::rebuild_playlist()
{
    m_playlist = tracks_for(m_music);
    std::shuffle(m_playlist.begin(), m_playlist.end(), m_rng);
    m_next_track = 0;
    m_loop_single = m_playlist.size() == 1;
}

void SoundSystem::set_track_filter(TrackFilter filter)
{
    m_filter = std::move(filter);
    if (m_music == Music::None) return;
    rebuild_playlist();
    const bool current_on = std::any_of(m_playlist.begin(), m_playlist.end(), [&](const Track& t) { return t.key == m_current_track; });
    if (m_previewing || current_on) {
        // Keep playing what's on; it loops only if it's now the only song.
        return;
    }
    // The song playing was turned off: on to another, or silence.
    ++m_generation;
    m_mixer.stop_music(1.0f);
    m_current_track = {};
    m_music_started = false;
    if (!m_playlist.empty()) start_next_track();
}

void SoundSystem::preview(const ResourceKey& track)
{
    if (!m_mixer.is_open() || !m_resources.find(track)) return;
    ++m_generation;
    m_mixer.stop_music(0.5f);
    m_preview_request = track;
    m_music_started = false;
    // A decode already under way finishes first (update() then starts this one).
    if (!m_pending.valid()) start_next_track();
}

void SoundSystem::set_music(Music music)
{
    if (music == m_music) return;
    m_music = music;
    ++m_generation;
    m_previewing = false;
    m_preview_request.reset();
    m_mixer.stop_music(1.5f);
    rebuild_playlist();
    m_music_started = false;
    m_current_track = {};
    if (!m_playlist.empty()) {
        log::info("Music: {} track(s) for this screen", m_playlist.size());
        start_next_track();
    }
}

void SoundSystem::start_next_track()
{
    if (m_pending.valid() || !m_mixer.is_open()) return;
    if (m_preview_request) {
        // A song asked for on the Audio page.
        const ResourceKey key = *m_preview_request;
        m_preview_request.reset();
        if (auto at = m_resources.find(key); at && at->package) {
            m_current_track = key;
            m_previewing = true;
            m_pending_generation = m_generation;
            m_pending = std::async(std::launch::async, decode_track, at->package->path(), key);
            return;
        }
    }
    m_previewing = false;
    if (m_playlist.empty()) return;
    const Track t = m_playlist[m_next_track % m_playlist.size()];
    ++m_next_track;
    m_current_track = t.key;
    m_pending_generation = m_generation;
    m_pending = std::async(std::launch::async, decode_track, t.package, t.key);
}

void SoundSystem::update()
{
    // The ambience, for what the camera sees now.
    const auto now = std::chrono::steady_clock::now();
    const double dt = m_last_update == std::chrono::steady_clock::time_point{}
        ? 0.0
        : std::min(0.25, std::chrono::duration<double>(now - m_last_update).count());
    m_last_update = now;
    if (m_scene.where != m_ambience_where) {
        // A different place: what was heard fades as the new place's sounds come up.
        m_ambience.stop(1.0f);
        m_ambience_where = m_scene.where;
    }
    if (m_scene.where != AmbienceScene::Where::None) {
        m_ambience.update(dt, m_scene);
        m_ambience_log += dt;
        if (m_ambience_log >= 60.0) {
            m_ambience_log = 0;
            log::info("Ambience: {}", m_ambience.describe());
        }
    }

    if (m_pending.valid() && m_pending.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        auto sound = m_pending.get();
        if (m_pending_generation != m_generation) { // decoded for a screen we've since left
            start_next_track();
            return;
        }
        if (sound && (m_previewing || !m_playlist.empty()) && m_mixer.is_open()) {
            m_mixer.play_music(std::move(sound), !m_previewing && m_loop_single, m_previewing ? 0.3f : 1.5f);
            m_music_started = true;
        } else if (!sound && !m_previewing) {
            m_playlist.clear(); // don't retry a track that won't decode every frame
        } else if (!sound) {
            m_previewing = false;
            start_next_track();
        }
        return;
    }
    // A finished track: move on to the next one in the list.
    if (m_music_started && !m_pending.valid() && m_mixer.music_id() == 0 && !m_playlist.empty())
        start_next_track();
}

} // namespace genie

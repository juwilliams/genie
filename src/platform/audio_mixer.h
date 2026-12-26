#pragma once

#include "content/audio.h"

#include <array>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

struct SDL_AudioStream;

namespace genie {

// Mixes any number of decoded sounds into one 44.1 kHz stereo output.
// Sounds are resampled on the fly (linear), so clips keep their own rate.
// All calls are thread safe; SDL's audio thread pulls from mix().
class AudioMixer {
public:
    static constexpr int kRate = 44100;
    static constexpr int kChannels = 2;

    enum class Bus { Effects = 0, Ui = 1, Music = 2, Ambience = 3, Voice = 4, Count = 5 };

    AudioMixer() = default;
    ~AudioMixer();
    AudioMixer(const AudioMixer&) = delete;
    AudioMixer& operator=(const AudioMixer&) = delete;

    // Opens the default playback device. Without one, play() still works
    // (sounds are mixed into nothing), so the game runs silently.
    bool open(std::string& error);
    void close();
    bool is_open() const { return m_stream != nullptr; }

    // Starts a sound; returns its id (never 0). pan is -1 (left) .. 1 (right);
    // pitch scales the playback rate (2 is an octave up); `from` starts it that many seconds in.
    int play(std::shared_ptr<const PcmSound> sound, Bus bus, float volume = 1.0f, bool loop = false, float pan = 0.0f,
        float pitch = 1.0f, double from = 0.0);
    void stop(int id, float fade_seconds = 0.0f);
    void stop_bus(Bus bus, float fade_seconds = 0.0f);
    bool playing(int id) const;
    double position(int id) const; // seconds into its sound, 0 if it has ended
    void set_voice_volume(int id, float volume, float pan = 0.0f);

    // One music track at a time: a new one fades in while the old fades out.
    void play_music(std::shared_ptr<const PcmSound> sound, bool loop = true, float fade_seconds = 1.5f);
    void stop_music(float fade_seconds = 1.5f);
    int music_id() const;

    void set_bus_volume(Bus bus, float volume);
    float bus_volume(Bus bus) const;
    void set_master_volume(float volume);

    // The Audio page's Audio Quality, 1 (low) .. 3 (high): how many sounds
    // play at once (16, 32 or 64 besides the music and ambience; a sound past
    // that is skipped) and, at low, plain rather than smoothed resampling.
    void set_quality(int level);
    int quality() const;
    static int voice_limit(int quality);

    // Mixes `frames` stereo frames into `out` (interleaved). Public for tests.
    void mix(int16_t* out, int frames);
    size_t active_voices() const;

private:
    struct Voice {
        int id = 0;
        std::shared_ptr<const PcmSound> sound;
        Bus bus = Bus::Effects;
        double position = 0.0; // in source frames
        double step = 1.0;     // source frames a output frame
        float volume = 1.0f;
        float pan = 0.0f;
        float fade = 1.0f;      // current fade gain
        float fade_delta = 0.0f; // a output frame
        bool loop = false;
        bool stopping = false;
    };
    static void callback(void* user, SDL_AudioStream* stream, int additional, int total);
    int start_locked(std::shared_ptr<const PcmSound> sound, Bus bus, float volume, bool loop, float pan, float pitch = 1.0f, double from = 0.0);
    void fade_out_locked(Voice& v, float seconds);

    mutable std::mutex m_mutex;
    SDL_AudioStream* m_stream = nullptr;
    std::vector<Voice> m_voices;
    std::vector<float> m_scratch;
    std::array<float, static_cast<size_t>(Bus::Count)> m_bus_volume{1.0f, 1.0f, 0.7f, 0.8f, 1.0f};
    float m_master = 1.0f;
    int m_quality = 3;
    int m_next_id = 1;
    int m_music = 0;
};

} // namespace genie

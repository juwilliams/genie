#include "platform/audio_mixer.h"


#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>

namespace genie {

AudioMixer::~AudioMixer()
{
    close();
}

bool AudioMixer::open(std::string& error)
{
    if (m_stream) return true;
    if (!SDL_WasInit(SDL_INIT_AUDIO) && !SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        error = SDL_GetError();
        return false;
    }
    SDL_AudioSpec spec{};
    spec.format = SDL_AUDIO_S16;
    spec.channels = kChannels;
    spec.freq = kRate;
    m_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, &AudioMixer::callback, this);
    if (!m_stream) {
        error = SDL_GetError();
        return false;
    }
    SDL_ResumeAudioStreamDevice(m_stream);
    return true;
}

void AudioMixer::close()
{
    if (m_stream) {
        SDL_DestroyAudioStream(m_stream); // stops the callback before returning
        m_stream = nullptr;
    }
    std::lock_guard lock(m_mutex);
    m_voices.clear();
    m_music = 0;
}

void AudioMixer::callback(void* user, SDL_AudioStream* stream, int additional, int /*total*/)
{
    auto* self = static_cast<AudioMixer*>(user);
    constexpr int kFrameBytes = kChannels * static_cast<int>(sizeof(int16_t));
    int frames = additional / kFrameBytes;
    int16_t buffer[1024 * kChannels];
    while (frames > 0) {
        const int n = std::min(frames, 1024);
        self->mix(buffer, n);
        SDL_PutAudioStreamData(stream, buffer, n * kFrameBytes);
        frames -= n;
    }
}

int AudioMixer::start_locked(std::shared_ptr<const PcmSound> sound, Bus bus, float volume, bool loop, float pan, float pitch,
    double from)
{
    if (!sound || sound->channels <= 0 || sound->rate <= 0 || sound->frames() == 0) return 0;
    if (bus != Bus::Music && bus != Bus::Ambience) {
        // Past the quality's limit a new sound is skipped (the ones playing carry on).
        const auto busy = std::count_if(m_voices.begin(), m_voices.end(), [](const Voice& v) {
            return v.bus != Bus::Music && v.bus != Bus::Ambience && !v.stopping;
        });
        if (busy >= voice_limit(m_quality)) return 0;
    }
    Voice v;
    v.id = m_next_id++;
    if (m_next_id <= 0) m_next_id = 1;
    v.step = static_cast<double>(sound->rate) / kRate * std::clamp(static_cast<double>(pitch), 0.25, 4.0);
    v.position = std::max(0.0, from) * sound->rate;
    v.sound = std::move(sound);
    v.bus = bus;
    v.volume = volume;
    v.pan = std::clamp(pan, -1.0f, 1.0f);
    v.loop = loop;
    m_voices.push_back(std::move(v));
    return m_voices.back().id;
}

int AudioMixer::play(std::shared_ptr<const PcmSound> sound, Bus bus, float volume, bool loop, float pan, float pitch,
    double from)
{
    std::lock_guard lock(m_mutex);
    return start_locked(std::move(sound), bus, volume, loop, pan, pitch, from);
}

void AudioMixer::fade_out_locked(Voice& v, float seconds)
{
    v.stopping = true;
    if (seconds <= 0.0f) {
        v.fade = 0.0f;
        v.fade_delta = -1.0f;
    } else {
        v.fade_delta = -1.0f / (seconds * kRate);
    }
}

void AudioMixer::stop(int id, float fade_seconds)
{
    std::lock_guard lock(m_mutex);
    for (auto& v : m_voices)
        if (v.id == id) fade_out_locked(v, fade_seconds);
}

void AudioMixer::stop_bus(Bus bus, float fade_seconds)
{
    std::lock_guard lock(m_mutex);
    for (auto& v : m_voices)
        if (v.bus == bus) fade_out_locked(v, fade_seconds);
    if (bus == Bus::Music) m_music = 0;
}

double AudioMixer::position(int id) const
{
    std::lock_guard lock(m_mutex);
    for (const Voice& v : m_voices)
        if (v.id == id) return v.position / v.sound->rate;
    return 0.0;
}

bool AudioMixer::playing(int id) const
{
    std::lock_guard lock(m_mutex);
    return std::any_of(m_voices.begin(), m_voices.end(), [&](const Voice& v) { return v.id == id && !v.stopping; });
}

void AudioMixer::set_voice_volume(int id, float volume, float pan)
{
    std::lock_guard lock(m_mutex);
    for (auto& v : m_voices) {
        if (v.id != id) continue;
        v.volume = volume;
        v.pan = std::clamp(pan, -1.0f, 1.0f);
    }
}

void AudioMixer::play_music(std::shared_ptr<const PcmSound> sound, bool loop, float fade_seconds)
{
    std::lock_guard lock(m_mutex);
    for (auto& v : m_voices)
        if (m_music && v.id == m_music) fade_out_locked(v, fade_seconds);
    m_music = start_locked(std::move(sound), Bus::Music, 1.0f, loop, 0.0f);
    if (m_music && fade_seconds > 0.0f) {
        auto& v = m_voices.back();
        v.fade = 0.0f;
        v.fade_delta = 1.0f / (fade_seconds * kRate);
    }
}

void AudioMixer::stop_music(float fade_seconds)
{
    // Only the one track: the lot's stereos play on this bus too.
    std::lock_guard lock(m_mutex);
    for (auto& v : m_voices)
        if (m_music && v.id == m_music) fade_out_locked(v, fade_seconds);
    m_music = 0;
}

int AudioMixer::music_id() const
{
    std::lock_guard lock(m_mutex);
    return m_music;
}

void AudioMixer::set_bus_volume(Bus bus, float volume)
{
    std::lock_guard lock(m_mutex);
    m_bus_volume[static_cast<size_t>(bus)] = std::clamp(volume, 0.0f, 1.0f);
}

float AudioMixer::bus_volume(Bus bus) const
{
    std::lock_guard lock(m_mutex);
    return m_bus_volume[static_cast<size_t>(bus)];
}

void AudioMixer::set_master_volume(float volume)
{
    std::lock_guard lock(m_mutex);
    m_master = std::clamp(volume, 0.0f, 1.0f);
}

int AudioMixer::voice_limit(int quality)
{
    return quality <= 1 ? 16 : quality == 2 ? 32 : 64;
}

void AudioMixer::set_quality(int level)
{
    std::lock_guard lock(m_mutex);
    m_quality = std::clamp(level, 1, 3);
}

int AudioMixer::quality() const
{
    std::lock_guard lock(m_mutex);
    return m_quality;
}

size_t AudioMixer::active_voices() const
{
    std::lock_guard lock(m_mutex);
    return m_voices.size();
}

void AudioMixer::mix(int16_t* out, int frames)
{
    std::lock_guard lock(m_mutex);
    m_scratch.assign(static_cast<size_t>(frames) * kChannels, 0.0f);
    const bool smooth = m_quality > 1;
    for (auto& v : m_voices) {
        const auto& s = *v.sound;
        const size_t count = s.frames();
        const int ch = s.channels;
        const float bus = m_bus_volume[static_cast<size_t>(v.bus)] * m_master * v.volume;
        // Constant-power pan.
        const float angle = (v.pan + 1.0f) * 0.25f * 3.14159265f;
        const float gl = std::cos(angle) * 1.41421356f, gr = std::sin(angle) * 1.41421356f;
        for (int f = 0; f < frames; ++f) {
            if (v.position >= static_cast<double>(count)) {
                if (!v.loop) break;
                v.position = std::fmod(v.position, static_cast<double>(count));
            }
            const size_t i0 = static_cast<size_t>(v.position);
            size_t i1 = i0 + 1;
            if (i1 >= count) i1 = v.loop ? 0 : i0;
            const float t = smooth ? static_cast<float>(v.position - static_cast<double>(i0)) : 0.0f;
            float l, r;
            if (ch == 1) {
                l = r = s.samples[i0] + (s.samples[i1] - s.samples[i0]) * t;
            } else {
                const int16_t* a = &s.samples[i0 * ch];
                const int16_t* b = &s.samples[i1 * ch];
                l = a[0] + (b[0] - a[0]) * t;
                r = a[1] + (b[1] - a[1]) * t;
            }
            v.fade = std::clamp(v.fade + v.fade_delta, 0.0f, 1.0f);
            const float g = bus * v.fade;
            m_scratch[static_cast<size_t>(f) * 2] += l * g * gl;
            m_scratch[static_cast<size_t>(f) * 2 + 1] += r * g * gr;
            v.position += v.step;
            if (v.fade <= 0.0f && v.fade_delta < 0.0f) break;
        }
        if (v.fade >= 1.0f && v.fade_delta > 0.0f) v.fade_delta = 0.0f;
    }
    std::erase_if(m_voices, [&](const Voice& v) {
        const bool done = (v.fade <= 0.0f && v.fade_delta < 0.0f) || (!v.loop && v.position >= static_cast<double>(v.sound->frames()));
        if (done && v.id == m_music) m_music = 0;
        return done;
    });
    for (size_t i = 0; i < m_scratch.size(); ++i) {
        // Soft knee above ~0.8 of full scale so many voices don't wrap.
        float x = m_scratch[i] / 32768.0f;
        const float a = std::fabs(x);
        if (a > 0.8f) x = std::copysign(0.8f + 0.2f * std::tanh((a - 0.8f) / 0.2f), x);
        out[i] = static_cast<int16_t>(std::lrint(std::clamp(x, -1.0f, 1.0f) * 32767.0f));
    }
}

} // namespace genie

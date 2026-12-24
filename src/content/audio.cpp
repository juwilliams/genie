#include "content/audio.h"

#include "content/hash.h"

#include <algorithm>
#include <charconv>
#include <cstring>
#include <format>

#define MINIMP3_IMPLEMENTATION
#define MINIMP3_NO_SIMD
#include "minimp3.h"

#include "speex/speex.h"

namespace genie {
namespace {

uint16_t u16(std::span<const uint8_t> d, size_t at) { return static_cast<uint16_t>(d[at] | d[at + 1] << 8); }
uint32_t u32(std::span<const uint8_t> d, size_t at)
{
    return static_cast<uint32_t>(d[at]) | static_cast<uint32_t>(d[at + 1]) << 8 | static_cast<uint32_t>(d[at + 2]) << 16 |
           static_cast<uint32_t>(d[at + 3]) << 24;
}

// EA XA predictor pairs, picked by a block's high nibble.
constexpr int kXaCoefficients[4][2] = {{0, 0}, {240, 0}, {460, -208}, {392, -220}};

} // namespace

std::optional<PcmSound> decode_xa(std::span<const uint8_t> data, std::string& error)
{
    if (data.size() < 24 || data[0] != 'X' || data[1] != 'A') {
        error = "not Maxis XA audio";
        return std::nullopt;
    }
    PcmSound out;
    const uint32_t decoded_bytes = u32(data, 4);
    out.channels = u16(data, 10);
    out.rate = static_cast<int>(u32(data, 12));
    if (out.channels < 1 || out.channels > 2 || out.rate < 4000 || out.rate > 96000) {
        error = std::format("XA audio with {} channels at {} Hz", out.channels, out.rate);
        return std::nullopt;
    }
    const size_t channels = static_cast<size_t>(out.channels);
    const size_t wanted = decoded_bytes / 2;
    out.samples.reserve(wanted);
    int prev1[2] = {0, 0}, prev2[2] = {0, 0};
    // Each block: a header byte per channel (predictor, shift), then 14 bytes
    // a channel of 4-bit samples, two to a byte, channels interleaved.
    const size_t block = 15 * channels;
    for (size_t at = 24; at + block <= data.size() && out.samples.size() < wanted; at += block) {
        int c0[2], c1[2], shift[2];
        for (size_t ch = 0; ch < channels; ++ch) {
            const uint8_t h = data[at + ch];
            c0[ch] = kXaCoefficients[(h >> 4) & 3][0];
            c1[ch] = kXaCoefficients[(h >> 4) & 3][1];
            shift[ch] = 20 - (h & 0x0F);
        }
        const size_t body = at + channels;
        for (size_t i = 0; i < 14; ++i) {
            for (int nibble = 4; nibble >= 0; nibble -= 4) {
                for (size_t ch = 0; ch < channels; ++ch) {
                    const uint8_t b = data[body + i * channels + ch];
                    int v = (b >> nibble) & 0x0F;
                    if (v & 8) v -= 16;
                    int s = (v * (1 << shift[ch]) + prev1[ch] * c0[ch] + prev2[ch] * c1[ch] + 0x80) >> 8;
                    s = std::clamp(s, -32768, 32767);
                    prev2[ch] = prev1[ch];
                    prev1[ch] = s;
                    out.samples.push_back(static_cast<int16_t>(s));
                }
            }
        }
    }
    if (out.samples.size() > wanted) out.samples.resize(wanted - wanted % channels);
    if (out.samples.empty()) {
        error = "XA audio with no samples";
        return std::nullopt;
    }
    return out;
}

std::optional<PcmSound> decode_mp3(std::span<const uint8_t> data, std::string& error)
{
    mp3dec_t decoder;
    mp3dec_init(&decoder);
    PcmSound out;
    mp3d_sample_t pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
    size_t at = 0;
    while (at < data.size()) {
        mp3dec_frame_info_t info{};
        const int remaining = static_cast<int>(std::min<size_t>(data.size() - at, 1 << 20));
        const int samples = mp3dec_decode_frame(&decoder, data.data() + at, remaining, pcm, &info);
        if (info.frame_bytes == 0) break;
        at += static_cast<size_t>(info.frame_bytes);
        if (samples == 0) continue;
        if (out.channels == 0) {
            out.channels = info.channels;
            out.rate = info.hz;
        }
        if (info.channels != out.channels) continue; // a stray frame
        out.samples.insert(out.samples.end(), pcm, pcm + static_cast<size_t>(samples) * static_cast<size_t>(info.channels));
    }
    if (out.samples.empty()) {
        error = "no MPEG audio frames";
        return std::nullopt;
    }
    return out;
}

// The Sims' voices: "SPX1", the channels (a byte), the size once decoded,
// the Speex mode (2: ultra-wideband, 32 kHz) and the samples in a frame (16
// bits), then the frames, each after its length in a byte.
std::optional<PcmSound> decode_speex(std::span<const uint8_t> data, std::string& error)
{
    constexpr size_t kHeader = 15;
    if (data.size() < kHeader || std::memcmp(data.data(), "SPX1", 4) != 0) {
        error = "not SPX1 audio";
        return std::nullopt;
    }
    const int channels = data[4];
    const size_t wanted = u32(data, 5) / 2;
    const uint32_t mode = u32(data, 9);
    if (channels != 1 || mode > 2) {
        error = std::format("SPX1 audio with {} channels in mode {}", channels, mode);
        return std::nullopt;
    }
    void* decoder = speex_decoder_init(speex_lib_get_mode(static_cast<int>(mode)));
    if (!decoder) {
        error = "no Speex decoder";
        return std::nullopt;
    }
    SpeexBits bits;
    speex_bits_init(&bits);
    int frame = 0, rate = 0, enhance = 1;
    speex_decoder_ctl(decoder, SPEEX_GET_FRAME_SIZE, &frame);
    speex_decoder_ctl(decoder, SPEEX_GET_SAMPLING_RATE, &rate);
    speex_decoder_ctl(decoder, SPEEX_SET_ENH, &enhance);
    PcmSound out;
    out.channels = 1;
    out.rate = rate;
    std::vector<spx_int16_t> pcm(static_cast<size_t>(std::max(frame, 0)));
    for (size_t at = kHeader; at < data.size();) {
        const size_t size = data[at++];
        if (size == 0 || at + size > data.size()) break;
        speex_bits_read_from(&bits, reinterpret_cast<const char*>(data.data() + at), static_cast<int>(size));
        at += size;
        if (speex_decode_int(decoder, &bits, pcm.data()) != 0) break;
        out.samples.insert(out.samples.end(), pcm.begin(), pcm.end());
    }
    speex_bits_destroy(&bits);
    speex_decoder_destroy(decoder);
    // (The last frame is filled up with silence.)
    if (wanted && out.samples.size() > wanted) out.samples.resize(wanted);
    if (out.samples.empty()) {
        error = "no Speex frames";
        return std::nullopt;
    }
    return out;
}

std::optional<PcmSound> decode_wav(std::span<const uint8_t> data, std::string& error)
{
    if (data.size() < 12 || std::memcmp(data.data(), "RIFF", 4) != 0 || std::memcmp(data.data() + 8, "WAVE", 4) != 0) {
        error = "not a WAVE file";
        return std::nullopt;
    }
    PcmSound out;
    int bits = 0;
    for (size_t at = 12; at + 8 <= data.size();) {
        const uint32_t size = u32(data, at + 4);
        const size_t body = at + 8;
        if (body + size > data.size()) break;
        if (std::memcmp(data.data() + at, "fmt ", 4) == 0 && size >= 16) {
            if (u16(data, body) != 1) {
                error = "compressed WAVE audio";
                return std::nullopt;
            }
            out.channels = u16(data, body + 2);
            out.rate = static_cast<int>(u32(data, body + 4));
            bits = u16(data, body + 14);
        } else if (std::memcmp(data.data() + at, "data", 4) == 0 && out.channels > 0) {
            if (bits == 16) {
                out.samples.resize(size / 2);
                std::memcpy(out.samples.data(), data.data() + body, out.samples.size() * 2);
            } else if (bits == 8) {
                for (size_t i = 0; i < size; ++i) out.samples.push_back(static_cast<int16_t>((data[body + i] - 128) << 8));
            }
        }
        at = body + size + (size & 1);
    }
    if (out.samples.empty() || out.channels < 1) {
        error = "WAVE file without 8 or 16-bit samples";
        return std::nullopt;
    }
    return out;
}

std::optional<PcmSound> decode_audio(std::span<const uint8_t> data, std::string& error)
{
    if (data.size() >= 2 && data[0] == 'X' && data[1] == 'A') return decode_xa(data, error);
    if (data.size() >= 4 && std::memcmp(data.data(), "RIFF", 4) == 0) return decode_wav(data, error);
    if (data.size() >= 4 && std::memcmp(data.data(), "SPX1", 4) == 0) return decode_speex(data, error);
    if (data.size() >= 3 && ((data[0] == 0xFF && (data[1] & 0xE0) == 0xE0) || std::memcmp(data.data(), "ID3", 3) == 0)) {
        return decode_mp3(data, error);
    }
    error = "audio in a format not read yet";
    return std::nullopt;
}

std::optional<std::vector<std::pair<uint32_t, uint32_t>>> parse_hit_list(std::span<const uint8_t> data, std::string& error)
{
    if (data.size() < 8) {
        error = "hit list too short";
        return std::nullopt;
    }
    const uint32_t count = u32(data, 4);
    if (8 + static_cast<size_t>(count) * 8 > data.size()) {
        error = "hit list cut short";
        return std::nullopt;
    }
    std::vector<std::pair<uint32_t, uint32_t>> out;
    for (uint32_t i = 0; i < count; ++i) out.emplace_back(u32(data, 8 + i * 8), u32(data, 12 + i * 8));
    return out;
}

std::optional<uint32_t> sound_track_event(std::span<const uint8_t> data)
{
    const std::string_view text(reinterpret_cast<const char*>(data.data()), data.size());
    size_t at = text.find("key=\"0xff3c2160\"");
    if (at == std::string_view::npos) at = text.find("key=\"0xFF3C2160\"");
    if (at == std::string_view::npos) return std::nullopt;
    at = text.find('>', at);
    if (at == std::string_view::npos) return std::nullopt;
    uint32_t v = 0;
    const char* first = text.data() + at + 1;
    const char* last = text.data() + text.size();
    while (first < last && (*first == ' ' || *first == '\t')) ++first;
    if (last - first > 2 && first[0] == '0' && (first[1] == 'x' || first[1] == 'X')) {
        if (std::from_chars(first + 2, last, v, 16).ec != std::errc()) return std::nullopt;
    } else if (std::from_chars(first, last, v).ec != std::errc()) {
        return std::nullopt;
    }
    return v;
}

void SoundLibrary::index()
{
    if (m_indexed) return;
    m_indexed = true;
    for (const ResourceKey& k : m_resources.keys_of_type(type_ids::Audio)) {
        m_audio.emplace(static_cast<uint64_t>(k.instance_high) << 32 | k.instance, k);
    }
    for (const ResourceKey& k : m_resources.keys_of_type(type_ids::SoundHitList)) m_hit_lists.emplace(k.instance, k);
    for (const ResourceKey& k : m_resources.keys_of_type(type_ids::SoundTrack)) m_tracks.emplace(k.instance, k);
}

std::optional<ResourceKey> SoundLibrary::named_audio(std::string_view name)
{
    return audio(instance_hash(name), instance_high_hash(name));
}

size_t SoundLibrary::audio_count()
{
    index();
    return m_audio.size();
}

std::optional<ResourceKey> SoundLibrary::audio(uint32_t instance, uint32_t instance_high)
{
    index();
    auto it = m_audio.find(static_cast<uint64_t>(instance_high) << 32 | instance);
    if (it == m_audio.end()) return std::nullopt;
    return it->second;
}

std::vector<ResourceKey> SoundLibrary::clips(uint32_t event_instance)
{
    index();
    std::vector<ResourceKey> out;
    auto it = m_hit_lists.find(event_instance);
    // An event without a hit list of its own may play another's (its track names it).
    for (int hop = 0; it == m_hit_lists.end() && hop < 2; ++hop) {
        const auto track = m_tracks.find(event_instance);
        if (track == m_tracks.end()) return out;
        std::string track_error;
        const auto data = m_resources.read(track->second, track_error);
        const auto target = data ? sound_track_event(*data) : std::nullopt;
        if (!target || *target == event_instance) return out;
        event_instance = *target;
        it = m_hit_lists.find(event_instance);
    }
    if (it == m_hit_lists.end()) return out;
    std::string error;
    auto data = m_resources.read(it->second, error);
    auto list = data ? parse_hit_list(*data, error) : std::nullopt;
    if (!list) return out;
    for (const auto& [lo, hi] : *list) {
        if (auto key = audio(lo, hi)) out.push_back(*key);
    }
    return out;
}

} // namespace genie

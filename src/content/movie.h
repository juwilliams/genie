#pragma once

#include "content/audio.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace genie {

// One of the game's movies (TSData/Res/Movies/**/*.movie: what its TVs,
// computers and game consoles show): Electronic Arts' MAD video, a stream of
// chunks (a four letter name and a length, itself included):
//
//   MADk  a whole picture
//   MADm  a picture made from the last MADk or MADm, moved about and changed
//   MADe  the same, but no later picture is made from it
//   SCHl, SCDl, SCEl  the sound: its settings, a piece of it, its end
//
// The pictures come one after another, so they are read in order: next()
// until it says there are no more, rewind() to start over.
class Movie {
public:
    static std::optional<Movie> parse(std::vector<uint8_t> data, std::string& error);

    int width() const { return m_width; }
    int height() const { return m_height; }
    size_t frames() const { return m_frames.size(); }
    double frame_seconds() const { return m_frame_seconds; }
    double seconds() const { return m_frame_seconds * static_cast<double>(m_frames.size()); }
    // Its sound, decoded; no samples if it has none.
    const PcmSound& sound() const { return m_sound; }

    // Decodes the next picture; false at the end.
    bool next();
    void rewind() { m_at = 0; }
    size_t position() const { return m_at; } // pictures decoded so far
    // The picture last decoded: brightness, then the two colors at half size.
    const std::vector<uint8_t>& plane(size_t i) const { return m_now.planes[i]; }
    // The same as RGBA pixels.
    void rgba(std::vector<uint8_t>& out) const;

private:
    struct Chunk {
        size_t at = 0, size = 0; // past its name and length
        char kind = 0;           // 'k', 'm' or 'e'
    };
    struct Picture {
        std::vector<uint8_t> planes[3];
    };
    bool decode_picture(std::span<const uint8_t> data, bool from_last);
    bool read_sound(const std::vector<Chunk>& chunks, std::span<const uint8_t> header);

    std::vector<uint8_t> m_data;
    std::vector<Chunk> m_frames;
    int m_width = 0, m_height = 0;
    double m_frame_seconds = 1.0 / 15;
    PcmSound m_sound;
    size_t m_at = 0;
    Picture m_now, m_last; // shown, and the one the next is made from
};

} // namespace genie

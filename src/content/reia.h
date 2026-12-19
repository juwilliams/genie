#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace genie {

// A neighborhood's animated preview (<prefix>_Neighborhood.reia), as the main
// menu's chooser plays it. The file is RIFF-like: a "Reia" "head" chunk (width,
// height, frames per second as a fraction, frame count), then one "frme" chunk
// a frame. Each frame is 32x32 blocks, left to right and top to bottom: a block
// is either kept from the last frame (a 0 byte) or follows run-length coded
// (a signed count byte: n >= 0 means n + 1 pixels follow, n < 0 means one pixel
// repeated 1 - n times), pixels as B, G, R. After the first frame a block's
// pixels are added to the last frame's, byte by byte, wrapping at 256.
class ReiaVideo {
public:
    // Reads the header and finds the frames; decodes the first frame.
    bool open(std::vector<uint8_t> bytes, std::string& error);

    int width() const { return m_width; }
    int height() const { return m_height; }
    double fps() const { return m_fps; }
    size_t frame_count() const { return m_frames.size(); }
    size_t frame_index() const { return m_index; }

    // The current frame, as width * height RGBA (alpha 255).
    const std::vector<uint8_t>& rgba() const { return m_rgba; }

    // Decodes the next frame, going back to the first after the last.
    bool advance(std::string& error);

private:
    bool decode(size_t index, std::string& error);

    std::vector<uint8_t> m_bytes;
    std::vector<std::span<const uint8_t>> m_frames; // each frame's data, in m_bytes
    int m_width = 0, m_height = 0;
    double m_fps = 10;
    size_t m_index = 0;
    std::vector<uint8_t> m_rgba;
};

} // namespace genie

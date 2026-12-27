#pragma once

#include <cstdint>
#include <vector>

namespace genie {

// A part of a Sim shown as a mosaic, as the game does while it's undressed or
// using the toilet: a ball (`radius` in tiles) around one of its bones, or
// `along` the way from there to another.
struct PrivacySpot {
    const char* bone = "";
    float radius = 0;
    const char* toward = "";
    float along = 0;
};

// The parts a Sim's censorship flags name (person data 30, which the game's
// scripts set as clothes come off and clear once they're back on), for a Sim
// of that age (person data 58) and gender. Empty: nothing to hide.
std::vector<PrivacySpot> privacy_spots(int16_t flags, int16_t age_stage, bool female);

} // namespace genie

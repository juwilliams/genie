#pragma once

#include "content/resource_index.h"
#include "content/sim.h"

#include <cstdint>
#include <string>
#include <vector>

namespace genie {

// The game's flags on a Create a Sim part (a skin entry, GZPS).
namespace cas {
// Outfit slots ("outfit").
inline constexpr uint32_t kHair = 0x01;
inline constexpr uint32_t kFace = 0x02;
inline constexpr uint32_t kTop = 0x04;
inline constexpr uint32_t kBody = 0x08; // a full outfit
inline constexpr uint32_t kBottom = 0x10;
inline constexpr uint32_t kAccessory = 0x20;
// What a part is worn for ("category").
inline constexpr uint32_t kEveryday = 0x07;
inline constexpr uint32_t kSwimwear = 0x08;
inline constexpr uint32_t kPajamas = 0x10;
inline constexpr uint32_t kFormal = 0x20;
inline constexpr uint32_t kUnderwear = 0x40;
inline constexpr uint32_t kSkin = 0x80; // bare skin and the default faces
inline constexpr uint32_t kMaternity = 0x100;
inline constexpr uint32_t kAthletic = 0x200;
// "gender"
inline constexpr uint32_t kFemale = 0x01;
inline constexpr uint32_t kMale = 0x02;
// "flags": bit 0 keeps a part out of Create a Sim (townie uniforms,
// mannequins), bit 1 marks hats.
inline constexpr uint32_t kHidden = 0x01;
inline constexpr uint32_t kHat = 0x02;
// Hair colors ("hairtone").
inline constexpr int kBlack = 1, kBrown = 2, kBlond = 3, kRed = 4, kGrey = 6;
} // namespace cas

// One part Create a Sim can put on a Sim.
struct CasPart {
    ResourceKey key;
    std::string name;   // e.g. "afhairlong_brown"
    std::string family; // recolors of one part share a family
    uint32_t age = 0, gender = 0, category = 0, outfit = 0, flags = 0;
    int skin_tone = 0; // faces: the tone they're made for (0 for any)
    int hair_tone = 0; // hair: its color (0 for none)

    bool fits(char age_letter, char gender_letter) const;
    bool in_cas() const { return (flags & cas::kHidden) == 0; }
};

// Every part the game offers Create a Sim, read from the skin entries in its
// packages.
class CasCatalog {
public:
    void load(const ResourceIndex& resources);
    size_t size() const { return m_parts.size(); }

    // Parts Create a Sim shows for a slot, sorted by name. With `category`,
    // only parts worn for it. Hair is listed once per style, in `hair_tone`
    // where the style has it.
    std::vector<const CasPart*> parts(uint32_t outfit, char age, char gender, uint32_t category = 0) const;
    std::vector<const CasPart*> hair_styles(char age, char gender, int hair_tone) const;
    // The same part in another hair color, or the part itself.
    const CasPart* recolor(const CasPart& part, int hair_tone) const;
    // The game's plain face for an age, gender and skin tone.
    const CasPart* default_face(char age, char gender, int skin_tone) const;
    const CasPart* find(const ResourceKey& key) const;

    // A first look for a new Sim: the default face, a hair style and an
    // everyday outfit, picked by `seed` from the parts that fit.
    SimLook default_look(char age, char gender, int skin_tone, int hair_tone, uint32_t seed = 0) const;

private:
    std::vector<CasPart> m_parts;
};

} // namespace genie

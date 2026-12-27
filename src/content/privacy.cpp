#include "content/privacy.h"

namespace genie {

std::vector<PrivacySpot> privacy_spots(int16_t flags, int16_t age_stage, bool female)
{
    // The game's names for the flags (its "Censorship Flags" list, from bit 0):
    // pelvis, spine if female, head, left hand, right hand, left foot, right
    // foot, full body.
    constexpr int kPelvis = 0x01, kSpineIfFemale = 0x02, kHead = 0x04, kLeftHand = 0x08, kRightHand = 0x10, kLeftFoot = 0x20,
                  kRightFoot = 0x40, kFullBody = 0x80;
    constexpr int16_t kBaby = 1, kToddler = 2, kChild = 3;
    const float size = age_stage == kBaby ? 0.4f : age_stage == kToddler ? 0.55f : age_stage == kChild ? 0.75f : 1.0f;
    std::vector<PrivacySpot> out;
    const auto add = [&](const char* bone, float radius, const char* toward = "", float along = 0) {
        out.push_back({bone, radius * size, toward, along});
    };
    const bool all = flags & kFullBody;
    if (all || (flags & kPelvis)) {
        // The bone is at the waist: what's to hide is below it, wherever the
        // legs are (standing, or sitting on a toilet).
        add("pelvis", 0.18f);
        add("l_thigh", 0.2f, "l_calf", 0.25f);
        add("r_thigh", 0.2f, "r_calf", 0.25f);
    }
    if (all || ((flags & kSpineIfFemale) && female)) add("spine2", 0.27f);
    if (all || (flags & kHead)) add("head", 0.2f);
    if (all || (flags & kLeftHand)) add("l_hand", 0.12f);
    if (all || (flags & kRightHand)) add("r_hand", 0.12f);
    if (all || (flags & kLeftFoot)) add("l_foot", 0.15f);
    if (all || (flags & kRightFoot)) add("r_foot", 0.15f);
    if (all) {
        for (const char* bone : {"l_forearm", "r_forearm", "l_calf", "r_calf"}) add(bone, 0.2f);
    }
    return out;
}

} // namespace genie

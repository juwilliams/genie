#include "content/privacy.h"
#include "test_framework.h"

#include <algorithm>
#include <string_view>

using namespace genie;

namespace {
bool covers(const std::vector<PrivacySpot>& spots, std::string_view bone)
{
    return std::any_of(spots.begin(), spots.end(), [&](const PrivacySpot& s) { return s.bone == bone; });
}
} // namespace

TEST_CASE("privacy_spots_follow_the_censorship_flags")
{
    constexpr int16_t kAdult = 19, kChild = 3;
    CHECK(privacy_spots(0, kAdult, true).empty());
    CHECK(covers(privacy_spots(0x01, kAdult, false), "pelvis"));
    CHECK(!covers(privacy_spots(0x01, kAdult, true), "spine2"));
    CHECK(covers(privacy_spots(0x03, kAdult, true), "spine2"));
    CHECK(!covers(privacy_spots(0x03, kAdult, false), "spine2")); // "spine if female"
    CHECK(covers(privacy_spots(0x80, kAdult, false), "head"));
    CHECK(privacy_spots(0x01, kChild, false)[0].radius < privacy_spots(0x01, kAdult, false)[0].radius);
}

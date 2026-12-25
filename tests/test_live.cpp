#include "test_framework.h"

#include "app/game_clock.h"
#include "content/buy_catalog.h"
#include "content/object_interactions.h"
#include "gfx/lamps.h"
#include "gfx/lighting.h"

#include <algorithm>
#include <cmath>

using namespace genie;

TEST_CASE("the game clock runs at the chosen speed and wraps at midnight")
{
    GameClock clock(23 * 60 + 58);
    CHECK(clock.text() == "11:58 PM");
    CHECK(clock.advance(60) == 60); // a minute a second at normal speed
    CHECK(clock.text() == "12:58 AM");
    clock.set_speed(0);
    CHECK(clock.advance(30) == 0);
    CHECK(clock.text() == "12:58 AM");
    clock.set_speed(3);
    CHECK(clock.advance(1) == 3);
    CHECK(clock.text() == "1:06 AM");
    clock.skip_hours(11);
    CHECK(clock.text() == "12:06 PM");
    clock.set_speed(9);
    CHECK(clock.speed() == 3);
}

TEST_CASE("daylight follows the clock: bright at noon, dark and lamp-lit at night")
{
    const gfx::Lighting noon = gfx::lighting_at(12);
    const gfx::Lighting night = gfx::lighting_at(1);
    const gfx::Lighting dusk = gfx::lighting_at(19.5f);
    CHECK(noon.night == 0);
    CHECK(night.night == 1);
    CHECK(gfx::brightness(noon) > 0.95f);
    CHECK(gfx::brightness(night) < 0.35f);
    CHECK(noon.direction.y > 0.9f);
    // Low sun is warm: more red than blue.
    CHECK(dusk.sun.x > dusk.sun.z * 1.5f);
    // No jump anywhere through the day.
    for (int m = 0; m < 24 * 60; ++m) {
        const gfx::Lighting a = gfx::lighting_at(static_cast<float>(m) / 60), b = gfx::lighting_at(static_cast<float>(m + 1) / 60);
        CHECK(std::abs(gfx::brightness(a) - gfx::brightness(b)) < 0.03f);
    }
}

namespace {
void put16(std::vector<uint8_t>& d, uint16_t v) { d.push_back(static_cast<uint8_t>(v)); d.push_back(static_cast<uint8_t>(v >> 8)); }
void put32(std::vector<uint8_t>& d, uint32_t v) { put16(d, static_cast<uint16_t>(v)); put16(d, static_cast<uint16_t>(v >> 16)); }

// A format-0x4E interaction table: per entry action, guard, seven motive
// counts, flags, flags2, name index, 34 more fixed bytes, 6 bytes a motive row.
std::vector<uint8_t> interaction_table(const std::vector<std::pair<uint16_t, uint32_t>>& entries)
{
    std::vector<uint8_t> d(64, 0);
    put32(d, 0xFFFFFFFF);
    put32(d, 0x4E);
    put32(d, 0);
    put16(d, static_cast<uint16_t>(entries.size()));
    uint16_t tree = 0x2000;
    for (const auto& [flags, name] : entries) {
        put16(d, tree++);
        put16(d, tree++);
        for (int k = 0; k < 7; ++k) put32(d, k == 0 ? 2 : 0); // two motive rows for the first age
        put16(d, flags);
        put16(d, 0);
        put32(d, name);
        d.insert(d.end(), 34, 0);
        d.insert(d.end(), 2 * 6, 0);
    }
    return d;
}
} // namespace

TEST_CASE("object interactions read from the game's tables, keeping what a pie menu shows")
{
    StringTable names;
    for (const char* n : {"Sit", "Jump On", "*Set State", "Hidden Step", "Sit", "Nap ", ""}) names.entries.push_back({1, n, {}});
    const auto data = interaction_table({{0x0C01, 0}, {0x0040, 1}, {0x0C80, 2}, {0x8C00, 3}, {0x0C00, 4}, {0x0C00, 5}, {0x0C00, 6}});
    std::string error;
    const auto entries = parse_interaction_table(data, error);
    CHECK(entries.has_value());
    CHECK(entries->size() == 7);
    CHECK((*entries)[1].flags == 0x0040);
    CHECK((*entries)[5].name_index == 5);
    // Grown-ups: not the children's one, the debug one, the hidden step, the repeat or the blank.
    const auto adult = menu_names(*entries, names, true);
    CHECK(adult.size() == 2);
    CHECK(adult[0] == "Sit");
    CHECK(adult[1] == "Nap");
    // Children also get theirs.
    CHECK(menu_names(*entries, names, false).size() == 3);
    // A table cut short is refused.
    std::vector<uint8_t> cut(data.begin(), data.begin() + 200);
    CHECK(!parse_interaction_table(cut, error).has_value());
}

TEST_CASE("Buy mode snaps objects to whole tiles, one-tile objects mid-tile and two-tile ones on the seam")
{
    // A one-tile chair, its origin in its middle.
    const std::array<float, 4> chair{-0.45f, -0.4f, 0.45f, 0.45f};
    auto at = snap_to_tiles(chair, 0, 3.7f, 8.2f);
    CHECK(at[0] == 3.5f);
    CHECK(at[1] == 8.5f);
    at = snap_to_tiles(chair, 1, 0.1f, 0.9f);
    CHECK(at[0] == 0.5f);
    CHECK(at[1] == 0.5f);
    // A loveseat two tiles long, its origin in its first tile's middle: the
    // cursor is over its middle, the seam between its two tiles.
    const std::array<float, 4> loveseat{-0.5f, -0.45f, 1.5f, 0.45f};
    at = snap_to_tiles(loveseat, 0, 4.1f, 2.6f);
    CHECK(at[0] == 3.5f); // tiles 3 and 4
    CHECK(at[1] == 2.5f);
    // Turned a quarter, it runs along y instead.
    at = snap_to_tiles(loveseat, 1, 2.6f, 4.1f);
    CHECK(at[0] == 2.5f);
    CHECK(at[1] == 3.5f); // tiles 3 and 4 along y
    // A chair whose legs stand well inside its tile still goes in the middle of it.
    const std::array<float, 4> thin{-0.2f, -0.18f, 0.2f, 0.25f};
    at = snap_to_tiles(thin, 0, 6.9f, 2.1f);
    CHECK(at[0] == 6.5f);
    CHECK(at[1] == 2.5f);
}

TEST_CASE("selling a used object gives back its price less its first depreciation, but not below its limit")
{
    CHECK(buy_sale_value(1000, 150, 400) == 850);
    CHECK(buy_sale_value(1000, 800, 400) == 400);
    CHECK(buy_sale_value(100, 0, 0) == 100);
    CHECK(buy_sale_value(100, 0, 500) == 100); // never more than it cost
    CHECK(buy_sale_value(0, 10, 0) == 0);
}

namespace {
// A lighting file in the game's format (values made up for the test).
constexpr const char* kLightingText = R"(
# comment
set nhoodMap   0x0be702ef
setf hmLotShadowStrength 1.5
define matState(pct)
   lightingState mat&{pct} : day
   end
enddef
lightingState day
   skylight                      (1,1,1)  0.5   # ambient
   light sun      (1.5, 1.2, 2)    (1, .9, .8)     2
   light sky      (-1.5, -1.2, 2)  (.8,.8,.8)    .5
   light simFill1  (1, -1.2, 1) (1, 1, 1)  .5
   projectiveShadowStrength 0.73
end
lightingState dayNoPortals : day
   light sky      (0, 0, 1)  (1,1,1)    1
end
lightingState night
   skylight   (0.2, 0.2, 0.4)     1
   light sun      (-1.5, -1,  2)    (.5, .5, 1)      0.5
end
lightingState neighbourhood
   skylight (1, 1, 1) .25
   light sun (1.75, -2, 1.5) (1, 1, 1) 1.75
   lightMap   $nhoodMap
end
)";
} // namespace

TEST_CASE("the game's lighting file: states, inheritance, variables")
{
    const auto states = gfx::parse_lighting_states(kLightingText);
    CHECK(states.size() == 4);
    CHECK(!states.contains("matstate(pct)") && !states.contains("mat&{pct}"));
    const gfx::LightingState& day = states.at("day");
    CHECK(day.lights.size() == 3);
    CHECK(std::abs(day.skylight.x - 0.5f) < 1e-5f);
    CHECK(day.lights[0].name == "sun" && std::abs(day.lights[0].intensity - 2) < 1e-5f);
    CHECK(std::abs(day.lights[0].color.y - 0.9f) < 1e-5f && std::abs(day.lights[0].direction.z - 2) < 1e-5f);
    CHECK(std::abs(day.projective_shadow - 0.73f) < 1e-5f);
    // A child starts from its parent and replaces lights by name.
    const gfx::LightingState& child = states.at("daynoportals");
    CHECK(child.lights.size() == 3);
    CHECK(std::abs(child.lights[1].direction.z - 1) < 1e-5f && std::abs(child.lights[0].intensity - 2) < 1e-5f);
    CHECK(states.at("neighbourhood").light_map == 0x0be702efu);
    CHECK(day.light_map == 0);
}

TEST_CASE("with the game's lighting: day and night states, Sim fills, light that stops at 1")
{
    gfx::set_lighting_states(gfx::parse_lighting_states(kLightingText));
    const gfx::Lighting noon = gfx::lighting_at(12), night = gfx::lighting_at(1);
    CHECK(noon.saturate && !noon.two_sided);
    CHECK(noon.night == 0 && night.night == 1);
    // The game's Z-up (1.5, 1.2, 2) is the renderer's (1.5, 2, 1.2).
    CHECK(noon.direction.y > noon.direction.z && noon.direction.z > 0);
    CHECK(std::abs(noon.sun.x - 2.0f) < 1e-4f && std::abs(noon.sun.z - 1.6f) < 1e-4f);
    CHECK(noon.extra_count == 1 && noon.sim_fill_count == 1);
    CHECK(gfx::brightness(noon) > 0.95f);
    CHECK(gfx::brightness(night) < 0.7f);
    // Night is the night state, bluer than it is red.
    CHECK(night.ambient.z > night.ambient.x * 1.5f);
    // No jump anywhere through the day.
    for (int m = 0; m < 24 * 60; ++m) {
        const gfx::Lighting a = gfx::lighting_at(static_cast<float>(m) / 60), b = gfx::lighting_at(static_cast<float>(m + 1) / 60);
        CHECK(std::abs(gfx::brightness(a) - gfx::brightness(b)) < 0.03f);
    }
    // The neighbourhood has its own state, lighting the terrain from its light map.
    const gfx::Lighting hood = gfx::neighborhood_lighting();
    CHECK(hood.terrain_light_map && hood.night == 0);
    CHECK(std::abs(hood.sun.x - 1.75f) < 1e-4f);
    CHECK(!noon.terrain_light_map);
    gfx::set_lighting_states({});
    CHECK(!gfx::lighting_at(12).saturate);
}

TEST_CASE("the camera's position from its view-projection")
{
    const gfx::Mat4 vp = gfx::Mat4::perspective(0.8f, 1.5f, 0.5f, 500) * gfx::Mat4::look_at({3, 4, 5}, {0, 0, 0}, {0, 1, 0});
    float eye[4];
    gfx::eye_of(vp, eye);
    CHECK(std::abs(eye[0] - 3) < 1e-2f && std::abs(eye[1] - 4) < 1e-2f && std::abs(eye[2] - 5) < 1e-2f && eye[3] == 1);
}

TEST_CASE("every lamp that reaches a spot is in the spot's cell, however many there are")
{
    CHECK(gfx::sort_lamps({}).columns == 0);
    // A street of 200 lamps and one far off on its own.
    std::vector<gfx::PointLight> lamps;
    for (int i = 0; i < 200; ++i) lamps.push_back({{static_cast<float>(i) * 7.3f - 300, 5, static_cast<float>(i % 3) * 11}, 4.5f + static_cast<float>(i % 4)});
    lamps.push_back({{40, 2, 900}, 8});
    const gfx::LampCells cells = gfx::sort_lamps(lamps);
    CHECK(cells.columns <= 256);
    CHECK(cells.rows <= 256);
    CHECK(cells.starts.size() == static_cast<size_t>(cells.columns * cells.rows + 1));
    CHECK(cells.starts.back() == cells.lamps.size());
    bool all = true;
    for (size_t i = 0; i < lamps.size(); ++i) {
        for (const auto& [dx, dz] : {std::pair{0.0f, 0.0f}, std::pair{0.99f, 0.0f}, std::pair{-0.99f, 0.0f}, std::pair{0.0f, 0.99f}, std::pair{0.0f, -0.99f}}) {
            const float x = lamps[i].position.x + dx * lamps[i].radius, z = lamps[i].position.z + dz * lamps[i].radius;
            const int column = static_cast<int>((x - cells.origin[0]) / cells.size), row = static_cast<int>((z - cells.origin[1]) / cells.size);
            const size_t at = static_cast<size_t>(row * cells.columns + column);
            const auto first = cells.lamps.begin() + cells.starts[at], last = cells.lamps.begin() + cells.starts[at + 1];
            all = all && std::find(first, last, static_cast<uint32_t>(i)) != last;
        }
    }
    CHECK(all);
}

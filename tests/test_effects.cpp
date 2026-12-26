#include "test_framework.h"

#include "app/effects_player.h"

#include <cmath>

using namespace genie;

namespace {

// A directory with "puffs" (particles rising from a spot), "boats" (two
// meta-particles roaming, each a model) and "patch" (a decal).
std::shared_ptr<EffectsDirectory> small_directory()
{
    auto fx = std::make_shared<EffectsDirectory>();
    FxParticles puff;
    puff.texture = "puff";
    puff.life = {2, 2};
    puff.rate.values = {10};
    puff.rate_time = 1;
    puff.size.values = {3};
    puff.alpha.values = {1};
    puff.direction = {{0, 0, 1}, {0, 0, 1}};
    puff.speed = {1, 1};
    puff.rate_delay = {-1, -1};
    puff.rate_trigger = {-1, -1};
    fx->particles.push_back(puff);

    // Flies: as many kept about as the rate, wandering, pulled back to the food.
    FxParticles fly = puff;
    fly.texture = "fly";
    fly.flags = 2;
    fly.rate.values = {5};
    fly.life = {20, 20};
    fly.speed = {2, 2};
    fly.drag = 1;
    fly.walk = {true, {0.1f, 0.4f}, {1, 2}, 0.5f, 0.5f};
    fly.pull.on = true;
    fly.pull.range = 8;
    fly.pull.strength.values = {5};
    fx->particles.push_back(fly);

    FxModel boat;
    boat.model = "boat_cres";
    fx->models.push_back(boat);

    FxMetaParticles roam;
    roam.flags = 1ull << 33; // the rate is how many are about
    roam.base = "boat";
    roam.life = {100, 100};
    roam.rate.values = {2};
    roam.volume = {{-50, -50, 0}, {50, 50, 0}};
    roam.direction = {{1, 0, 0}, {1, 0, 0}};
    roam.speed = {5, 5};
    roam.rate_delay = {-1, -1};
    roam.rate_trigger = {-1, -1};
    fx->meta_particles.push_back(roam);

    FxDecal patch;
    patch.texture = "patch";
    patch.size.values = {20};
    patch.alpha.values = {0, 1};
    fx->decals.push_back(patch);

    auto visual = [&](const char* name, uint8_t kind, int index, const char* part = "") {
        FxVisual v;
        FxPart p;
        p.name = part;
        p.kind = kind;
        p.index = index;
        v.parts.push_back(p);
        fx->names[name] = static_cast<uint32_t>(fx->visuals.size());
        fx->visuals.push_back(v);
    };
    visual("puffs", FxPart::Particles, 0);
    visual("flies", FxPart::Particles, 1);
    visual("boat", FxPart::Model, 0);
    visual("boats", FxPart::MetaParticles, 0);
    visual("patch", FxPart::Decal, 0);
    return fx;
}

} // namespace

TEST_CASE("effects: names are found whatever their case")
{
    auto fx = small_directory();
    fx->names.clear();
    fx->names["puffs"] = 0;
    CHECK(fx->find("Puffs") == &fx->visuals[0]);
    CHECK(fx->find("none") == nullptr);
}

TEST_CASE("effects: particles rise from where an effect plays")
{
    EffectsPlayer player(small_directory());
    CHECK(player.start("missing", gfx::Mat4{}) == -1);
    const int id = player.start("puffs", gfx::Mat4::translation(100, 200, 5));
    CHECK(id > 0);
    for (int i = 0; i < 10; ++i) player.update(0.1f);
    std::vector<FxSprite> sprites;
    std::vector<FxDecalDraw> decals;
    std::vector<FxModelDraw> models;
    player.collect({1, 0, 0}, {0, 0, 1}, sprites, decals, models);
    CHECK(sprites.size() >= 8);
    CHECK(sprites.size() <= 12);
    for (const auto& s : sprites) {
        const float cx = (s.corners[0].x + s.corners[2].x) / 2, cz = (s.corners[0].z + s.corners[2].z) / 2;
        CHECK(std::fabs(cx - 100) < 0.01f);
        CHECK(cz >= 5 && cz <= 6.1f);                         // risen at most a second
        CHECK(std::fabs(s.corners[1].x - s.corners[0].x - 3) < 0.01f); // 3 across, facing the camera
        CHECK(s.texture == "puff");
    }
    player.stop(id);
    CHECK(player.playing() == 0);
}

TEST_CASE("effects: some are laid out as the camera sees them")
{
    // Its part is 2 along x: the way the thing it's on faces, or towards the camera.
    for (const uint32_t flags : {0u, 0x203u}) {
        auto fx = small_directory();
        fx->particles[0].speed = {0, 0};
        FxVisual& waves = fx->visuals[0];
        waves.flags = flags;
        waves.parts[0].offset = {2, 0, 0};
        EffectsPlayer player(fx);
        CHECK(player.start("puffs", gfx::Mat4::translation(100, 200, 5)) > 0);
        for (int i = 0; i < 5; ++i) player.update(0.1f);
        std::vector<FxSprite> sprites;
        std::vector<FxDecalDraw> decals;
        std::vector<FxModelDraw> models;
        player.collect({1, 0, 0}, {0, 0, 1}, sprites, decals, models); // looking along +y
        CHECK(!sprites.empty());
        for (const auto& s : sprites) {
            const float cx = (s.corners[0].x + s.corners[2].x) / 2, cy = (s.corners[0].y + s.corners[2].y) / 2;
            CHECK(std::fabs(cx - (flags ? 100 : 102)) < 0.01f);
            CHECK(std::fabs(cy - (flags ? 198 : 200)) < 0.01f);
        }
    }
}

TEST_CASE("effects: a bubble shows the picture a script picks, for as long as it says")
{
    auto fx = small_directory();
    fx->particles[0].flags |= 1u << 24;
    fx->particles[0].tiles_u = 16;
    EffectsPlayer player(fx);
    const int id = player.start("puffs", gfx::Mat4{});
    player.show(id, 6, 1.0f);
    for (int i = 0; i < 5; ++i) player.update(0.1f);
    std::vector<FxSprite> sprites;
    std::vector<FxDecalDraw> decals;
    std::vector<FxModelDraw> models;
    player.collect({1, 0, 0}, {0, 0, 1}, sprites, decals, models);
    CHECK(!sprites.empty());
    CHECK(std::fabs(sprites[0].uv[0] - 6.0f / 16) < 0.001f);
    for (int i = 0; i < 40; ++i) player.update(0.1f);
    CHECK(player.playing() == 0);
}

TEST_CASE("effects: flies stay about their food")
{
    EffectsPlayer player(small_directory());
    player.start("flies", gfx::Mat4{});
    float far = 0, moved = 0;
    for (int i = 0; i < 1000; ++i) {
        player.update(1 / 30.0f);
        std::vector<FxSprite> sprites;
        std::vector<FxDecalDraw> decals;
        std::vector<FxModelDraw> models;
        player.collect({1, 0, 0}, {0, 0, 1}, sprites, decals, models);
        CHECK(sprites.size() == 5); // the rate: so many kept about
        for (const auto& s : sprites) {
            const gfx::Vec3 at = (s.corners[0] + s.corners[2]) * 0.5f;
            far = std::max(far, std::sqrt(gfx::dot(at, at)));
            moved = std::max(moved, std::fabs(at.x));
        }
    }
    CHECK(moved > 0.1f); // every way, not only the one they set off
    CHECK(far < 3);      // at 2 a second for 20 seconds, 40 off without the pull
}

TEST_CASE("effects: roaming boats stay on the water")
{
    EffectsPlayer player(small_directory());
    // Water west of x = 0, land east of it.
    player.set_ground([](float x, float) { return x < 0 ? -5.0f : 5.0f; });
    player.set_water_level(0);
    player.start("boats", gfx::Mat4::translation(-60, 0, 0), true);
    for (int i = 0; i < 200; ++i) {
        player.update(0.1f);
        std::vector<FxSprite> sprites;
        std::vector<FxDecalDraw> decals;
        std::vector<FxModelDraw> models;
        player.collect({1, 0, 0}, {0, 0, 1}, sprites, decals, models);
        CHECK(models.size() == 2); // the rate: two about at once
        for (const auto& m : models) {
            CHECK(m.model == "boat_cres");
            CHECK(m.world.m[12] < 0); // never on land
        }
    }
}

TEST_CASE("effects: a decal lies where its effect plays")
{
    EffectsPlayer player(small_directory());
    player.start("patch", gfx::Mat4::translation(10, 20, 3) * gfx::Mat4::rotation_z(1.0f));
    std::vector<FxSprite> sprites;
    std::vector<FxDecalDraw> decals;
    std::vector<FxModelDraw> models;
    player.collect({1, 0, 0}, {0, 0, 1}, sprites, decals, models);
    CHECK(decals.size() == 1);
    CHECK(decals[0].texture == "patch");
    CHECK(std::fabs(decals[0].center.x - 10) < 1e-4f);
    CHECK(std::fabs(decals[0].size - 20) < 1e-4f);
    CHECK(std::fabs(decals[0].rotation - 1.0f) < 1e-4f);
    CHECK(decals[0].color[3] == 1.0f); // as it shows at its fullest
}

TEST_CASE("an effect with a course follows it, and stays at its end")
{
    FxMetaParticles light;
    // Out along x, then straight up, at a steady 1 a second.
    light.course = {{{1, 0, 0}, {1, 0, 0}, 1}, {{1, 0, 1}, {0, 0, 1}, 2}};
    const FxVec3 from{0, 0, 0}, velocity{1, 0, 0};
    CHECK(light.on_course(from, velocity, 0) == from);
    const FxVec3 half = light.on_course(from, velocity, 0.5f);
    CHECK(std::abs(half[0] - 0.5f) < 1e-5f);
    CHECK(std::abs(half[2]) < 1e-5f);
    CHECK(light.on_course(from, velocity, 1) == light.course[0].at);
    CHECK(light.on_course(from, velocity, 30) == light.course[1].at);
    // A course whose times go back ends there.
    light.course[1].time = 0.5f;
    CHECK(light.on_course(from, velocity, 30) == light.course[0].at);
}

TEST_CASE("a turned part sends its particles the way its own axes point, and what pulls on them stays put")
{
    auto fx = std::make_shared<EffectsDirectory>();
    FxParticles smoke;
    smoke.texture = "smoke";
    smoke.life = {10, 10};
    smoke.rate.values = {20};
    smoke.direction = {{0, 0, 1}, {0, 0, 1}};
    smoke.speed = {1, 1};
    smoke.size.values = {1};
    smoke.alpha.values = {1};
    smoke.force = {0, 0, 1};
    fx->particles.push_back(smoke);
    FxVisual v;
    FxPart p;
    p.kind = FxPart::Particles;
    p.index = 0;
    // As the game has a stove's smoke: its own z is the stove's y, the front.
    p.rotation = {1, 0, 0, 0, 0, -1, 0, 1, 0};
    v.parts.push_back(p);
    fx->names["stove"] = 0;
    fx->visuals.push_back(v);
    EffectsPlayer player(fx, 1);
    player.start("stove", gfx::Mat4{});
    for (int i = 0; i < 20; ++i) player.update(0.05f);
    float front = 0, up = 0;
    std::vector<FxSprite> sprites;
    std::vector<FxDecalDraw> decals;
    std::vector<FxModelDraw> models;
    player.collect({1, 0, 0}, {0, 0, 1}, sprites, decals, models);
    CHECK(!sprites.empty());
    for (const FxSprite& s : sprites) {
        front = std::max(front, (s.corners[0].y + s.corners[2].y) / 2);
        up = std::max(up, (s.corners[0].z + s.corners[2].z) / 2);
    }
    CHECK(front > 0.6f);
    CHECK(up > 0.2f);
}

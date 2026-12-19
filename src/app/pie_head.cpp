// The pie menu's head: a copy of the picked Sim, posed with the game's pie
// menu expression ("stayinAlive"), its head and neck turned toward the
// cursor, lit by the pie menu light rig and drawn in the middle of the menu.

#include "app/neighborhood_view.h"

#include "core/log.h"
#include "gfx/gl.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <random>

namespace genie {

namespace {

// Whether bone `b` is `root` or hangs from it.
bool in_subtree(const SimSkeleton& skeleton, size_t b, int root)
{
    for (int i = static_cast<int>(b); i >= 0; i = skeleton.bones[static_cast<size_t>(i)].parent) {
        if (i == root) return true;
    }
    return false;
}

// Turns bone `root` and everything below it about the bone's joint: `yaw`
// about the Sim's up axis (+Z), `pitch` about its left-right axis (+X). A
// posed Sim faces +Y: positive yaw turns the face toward -X, the right of
// the screen seen from in front, and positive pitch tips it up.
void turn_subtree(const SimSkeleton& skeleton, std::vector<SimTransform>& world, int root, float yaw, float pitch)
{
    if (root < 0) return;
    float pivot[3];
    world[static_cast<size_t>(root)].translation_column(pivot);
    const float up[3] = {0, 0, 1}, side[3] = {1, 0, 0};
    const SimTransform turn = SimTransform::rotation(up, yaw, pivot) * SimTransform::rotation(side, pitch, pivot);
    for (size_t b = 0; b < skeleton.bones.size(); ++b) {
        if (in_subtree(skeleton, b, root)) world[b] = turn * world[b];
    }
}

} // namespace

void NeighborhoodView::release_pie_head()
{
    if (m_pie_head && m_pie_head->model >= 0) m_model_renderer.remove(m_pie_head->model);
    m_pie_head.reset();
}

void NeighborhoodView::draw_pie_head(int width, int height, float cx, float cy, float half, float look_x, float look_y)
{
    if (!m_pie || m_selected_sim < 0 || static_cast<size_t>(m_selected_sim) >= m_walkers.size()) {
        if (m_pie_head) release_pie_head();
        return;
    }
    const int source = m_walkers[static_cast<size_t>(m_selected_sim)].model;
    const auto sim = m_animated_sims.find(source);
    if (sim == m_animated_sims.end()) return;
    if (m_pie_head && m_pie_head->source != source) release_pie_head();

    if (!m_pie_head) {
        PieHead head;
        head.source = source;
        head.copy = sim->second.model;
        // Only the head, as the game shows it: triangles on the head (and the
        // top of the neck just under it) are kept; the rest is left out.
        const SimSkeleton& rest = sim->second.rig.skeleton;
        if (const int neck = rest.find("neck"); neck >= 0) {
            float n[3];
            rest.bones[static_cast<size_t>(neck)].world.translation_column(n);
            const float cut = n[2] + 0.02f;
            // Joints the head follows (by bone id): the head and all on it, and the neck.
            std::vector<bool> bust;
            const int head_bone = rest.find("head");
            for (size_t b = 0; b < rest.bones.size(); ++b) {
                const int id = rest.bones[b].bone_id;
                if (id < 0 || id > 1023) continue;
                if (bust.size() <= static_cast<size_t>(id)) bust.resize(static_cast<size_t>(id) + 1);
                bust[static_cast<size_t>(id)] = static_cast<int>(b) == neck || (head_bone >= 0 && in_subtree(rest, b, head_bone));
            }
            for (size_t m = 0; m < head.copy.meshes.size() && m < sim->second.rig.meshes.size(); ++m) {
                const SimRig::Mesh& rig = sim->second.rig.meshes[m];
                const auto& pos = rig.positions;
                auto& idx = head.copy.meshes[m].indices;
                if (pos.empty()) continue;
                auto on_bust = [&](size_t v) {
                    if (v * 3 + 2 >= pos.size() || pos[v * 3 + 2] < cut) return false;
                    if (rig.bones.size() < v * 4 + 4 || rig.weights.size() < v * 4 + 4) return true;
                    int best = -1;
                    float most = 0;
                    for (size_t k = 0; k < 4; ++k) {
                        if (rig.weights[v * 4 + k] > most) {
                            most = rig.weights[v * 4 + k];
                            best = rig.bones[v * 4 + k];
                        }
                    }
                    return best >= 0 && static_cast<size_t>(best) < bust.size() && bust[static_cast<size_t>(best)];
                };
                std::vector<uint32_t> kept;
                for (size_t t = 0; t + 2 < idx.size(); t += 3) {
                    bool high = true;
                    for (int k = 0; k < 3 && high; ++k) high = on_bust(idx[t + static_cast<size_t>(k)]);
                    if (high) kept.insert(kept.end(), idx.begin() + static_cast<std::ptrdiff_t>(t), idx.begin() + static_cast<std::ptrdiff_t>(t) + 3);
                }
                idx = std::move(kept);
            }
        }
        head.model = m_model_renderer.add(head.copy);
        head.start = head.last = m_animation_time;
        // One of the game's six pie menu expressions, picked at random as the
        // game does; toddlers have their own.
        static std::mt19937 rng{std::random_device{}()};
        const char variant = static_cast<char>('A' + std::uniform_int_distribution<int>(0, 5)(rng));
        const char age = sim->second.rig.age;
        for (const char prefix : {age == 'p' ? 'p' : age == 'c' ? 'c' : 'a', 'a'}) {
            head.expression = animation(std::format("{}-expressions-pieMenu-loop-stayinAlive-{}_anim", prefix, variant));
            if (head.expression) break;
        }
        log::debug("Pie menu head: expression {}, head bone {}, neck bone {}", head.expression ? head.expression->name : "none",
            sim->second.rig.skeleton.find("head"), sim->second.rig.skeleton.find("neck"));
        m_pie_head = std::move(head);
    }
    PieHead& head = *m_pie_head;
    AnimatedSim& s = sim->second;
    const SimSkeleton& skeleton = s.rig.skeleton;
    if (skeleton.bones.empty()) return;

    // The body stands in its breathing idle; the face (everything below the
    // head bone) plays the expression, carried over relative to the head.
    const double t = m_animation_time - head.start;
    auto tick_of = [t](const Animation& a) {
        const double length = std::max(a.seconds(), 1e-3f);
        return static_cast<float>(std::fmod(t, length) / Animation::kSecondsPerTick);
    };
    std::vector<SimTransform> world;
    if (s.animation) world = pose_skeleton(skeleton, *s.animation, tick_of(*s.animation));
    const int head_bone = skeleton.find("head"), neck_bone = skeleton.find("neck");
    if (head.expression) {
        const auto face = pose_skeleton(skeleton, *head.expression, tick_of(*head.expression));
        if (world.empty()) {
            world = face;
        } else if (head_bone >= 0) {
            const SimTransform carry = world[static_cast<size_t>(head_bone)] * face[static_cast<size_t>(head_bone)].inverse();
            for (size_t b = 0; b < skeleton.bones.size(); ++b) {
                if (static_cast<int>(b) != head_bone && in_subtree(skeleton, b, head_bone)) world[b] = carry * face[b];
            }
        }
    }
    if (world.empty()) {
        world.reserve(skeleton.bones.size());
        for (const auto& bone : skeleton.bones) world.push_back(bone.world);
    }

    // The head follows the cursor, easing toward it; the neck takes a third.
    const float dx = look_x - cx, dy = look_y - cy;
    const float want_yaw = std::clamp(std::atan2(dx, 220.0f), -0.9f, 0.9f);
    const float want_pitch = std::clamp(std::atan2(-dy, 260.0f), -0.45f, 0.45f);
    const float dt = static_cast<float>(std::clamp(m_animation_time - head.last, 0.0, 0.1));
    head.last = m_animation_time;
    const float ease = 1 - std::exp(-dt * 9);
    head.yaw += (want_yaw - head.yaw) * ease;
    head.pitch += (want_pitch - head.pitch) * ease;
    turn_subtree(skeleton, world, neck_bone, head.yaw * 0.35f, head.pitch * 0.35f);
    turn_subtree(skeleton, world, head_bone, head.yaw * 0.65f, head.pitch * 0.65f);

    const auto joints = joint_transforms(skeleton, world);
    for (size_t m = 0; m < head.copy.meshes.size() && m < s.rig.meshes.size(); ++m) {
        if (s.rig.meshes[m].positions.empty()) continue;
        skin_sim_mesh(s.rig.meshes[m], joints, head.copy.meshes[m]);
        m_model_renderer.update_vertices(head.model, m, head.copy.meshes[m].vertices);
    }

    // A camera in front of the face, framing the head.
    float p[3] = {0, 0, 1.6f};
    if (head_bone >= 0) world[static_cast<size_t>(head_bone)].translation_column(p);
    // The renderer's space: the game's (x, y, z) is (x, z, -y). The face
    // looks down the game's +Y, which is -Z there.
    const gfx::Vec3 face{p[0], p[2] + 0.07f, -p[1]};
    // A little wider than tall, so big hair isn't cut off at the sides.
    constexpr float kWide = 1.2f;
    const float fovy = 0.5f, reach = 0.28f;
    const float distance = reach / std::tan(fovy / 2);
    const gfx::Vec3 eye = face + gfx::Vec3{0, 0.02f, -distance};
    gfx::Mat4 flip;
    flip.m[10] = -1;
    const gfx::Mat4 vp = gfx::Mat4::perspective(fovy, kWide, 0.05f, 10.0f) * gfx::Mat4::look_at(eye, face, {0, 1, 0}) * flip;

    // The pie menu light rig (Lights/LightRigs/PieMenu.txt): a warm key light
    // from the upper left and soft fills.
    gfx::Lighting light;
    light.direction = gfx::normalize(gfx::Vec3{0.45f, 0.55f, -0.75f});
    light.sun = {0.914f * 0.72f, 0.914f * 0.72f, 0.782f * 0.72f};
    light.ambient = {0.50f, 0.50f, 0.53f};
    light.night = 0;

    const int h = static_cast<int>(std::round(2 * half)), w = static_cast<int>(std::round(2 * half * kWide));
    const int x = static_cast<int>(std::round(cx - half * kWide)), y = height - static_cast<int>(std::round(cy + half));
    gl::Viewport(x, y, w, h);
    gl::Enable(gl::SCISSOR_TEST);
    gl::Scissor(x, y, w, h);
    gl::Clear(gl::DEPTH_BUFFER_BIT);
    gfx::ModelInstance instance{head.model, gfx::Mat4::game_to_view()};
    m_model_renderer.draw(vp, {instance}, light);
    gl::Disable(gl::SCISSOR_TEST);
    gl::Viewport(0, 0, width, height);
}

} // namespace genie

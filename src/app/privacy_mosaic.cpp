// The mosaic over a Sim that is undressed or on the toilet.
//
// The game's scripts say which parts of a Sim to hide (its censorship flags)
// and for how long. genie draws them after the rest of the scene: what is on
// the screen there, averaged into squares, wherever the Sim isn't behind
// something.

#include "app/neighborhood_view.h"

#include "content/privacy.h"
#include "core/log.h"
#include "gfx/gl.h"
#include "gfx/renderer2d.h"

#include <algorithm>
#include <cmath>

namespace genie {

namespace {

constexpr float kBody = 0.85f; // how much of a spot its body fills: a shower curtain hangs just past that

const char* kMosaicVS = R"(#version 450 core
uniform vec4 u_rect; // left, bottom, right, top on the screen (-1 to 1)
uniform float u_depth;
void main()
{
    vec2 at = vec2(gl_VertexID & 1, gl_VertexID >> 1);
    gl_Position = vec4(mix(u_rect.xy, u_rect.zw, at), u_depth, 1.0);
}
)";

// Whole squares only: one is hidden when its middle is in the spot.
const char* kMosaicFS = R"(#version 450 core
uniform sampler2D u_scene;
uniform vec4 u_spot; // x, y and radius, in pixels
uniform vec2 u_corner; // of one of the squares
uniform float u_square;
out vec4 color;
void main()
{
    vec2 corner = u_corner + floor((gl_FragCoord.xy - u_corner) / u_square) * u_square;
    if (distance(corner + 0.5 * u_square, u_spot.xy) > u_spot.z) discard;
    vec2 size = vec2(textureSize(u_scene, 0));
    vec3 sum = vec3(0.0);
    for (int x = 0; x < 4; ++x) {
        for (int y = 0; y < 4; ++y) sum += texture(u_scene, (corner + (vec2(x, y) + 0.5) * 0.25 * u_square) / size).rgb;
    }
    color = vec4(sum / 16.0, 1.0);
}
)";

} // namespace

bool NeighborhoodView::prepare_mosaic(int width, int height)
{
    MosaicPass& m = m_mosaic;
    if (m.failed || width <= 0 || height <= 0) return false;
    if (!m.program) {
        std::string error;
        m.program = gfx::compile_program(kMosaicVS, kMosaicFS, error);
        if (!m.program) {
            log::warn("Privacy mosaic: {}", error);
            m.failed = true;
            return false;
        }
        gl::GenVertexArrays(1, &m.vao);
        gl::GenTextures(1, &m.scene);
    }
    gl::BindTexture(gl::TEXTURE_2D, m.scene);
    if (m.width != width || m.height != height) {
        m.width = width;
        m.height = height;
        gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<GLint>(gl::RGBA8), width, height, 0, gl::RGBA, gl::UNSIGNED_BYTE, nullptr);
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, static_cast<GLint>(gl::LINEAR));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, static_cast<GLint>(gl::LINEAR));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<GLint>(gl::CLAMP_TO_EDGE));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<GLint>(gl::CLAMP_TO_EDGE));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAX_LEVEL, 0);
    }
    // The scene as drawn so far, on the screen or in a mirror's picture.
    gl::CopyTexSubImage2D(gl::TEXTURE_2D, 0, 0, 0, 0, 0, width, height);
    return true;
}

void NeighborhoodView::release_mosaic()
{
    MosaicPass& m = m_mosaic;
    if (m.scene) gl::DeleteTextures(1, &m.scene);
    if (m.vao) gl::DeleteVertexArrays(1, &m.vao);
    if (m.program) gl::DeleteProgram(m.program);
    m = {};
}

void NeighborhoodView::draw_mosaics(const gfx::Mat4& vp, int width, int height)
{
    if (m_selected < 0) return;
    constexpr size_t kCensorship = 30, kAgeStage = 58, kGender = 65; // person data
    // The way the camera looks (the scene's units), and how much a length
    // across it is magnified: both hold for a mirror's view too.
    const gfx::Vec3 ahead{vp.m[3], vp.m[7], vp.m[11]}, up{vp.m[1], vp.m[5], vp.m[9]};
    const float along = std::sqrt(gfx::dot(ahead, ahead));
    if (along < 1e-6f) return;
    const float magnified = std::sqrt(gfx::dot(up, up)) * static_cast<float>(height) / 2;
    for (const Walker& w : m_walkers) {
        if (w.away || w.instance >= m_instances.size() || !m_instances[w.instance].visible) continue;
        const auto o = m_vm_objects.find(static_cast<int16_t>(w.object_id));
        if (o == m_vm_objects.end() || o->second.person_data.size() <= kGender) continue;
        const std::vector<int16_t>& data = o->second.person_data;
        const auto spots = privacy_spots(data[kCensorship], data[kAgeStage], data[kGender] == 1);
        if (spots.empty()) continue;

        const gfx::Mat4& world = m_instances[w.instance].world;
        const float scale = std::sqrt(world.m[0] * world.m[0] + world.m[1] * world.m[1] + world.m[2] * world.m[2]);
        struct Shown {
            float x, y, radius, depth;
        };
        std::vector<Shown> on_screen; // in pixels
        float largest = 0;
        for (const PrivacySpot& spot : spots) {
            const gfx::Mat4 at = bone_world(w.instance, spot.bone);
            gfx::Vec3 p{at.m[12], at.m[13], at.m[14]};
            if (spot.along > 0) {
                const gfx::Mat4 to = bone_world(w.instance, spot.toward);
                p = p + (gfx::Vec3{to.m[12], to.m[13], to.m[14]} - p) * spot.along;
            }
            const float radius = spot.radius * scale;
            const auto row = [&](int r, const gfx::Vec3& v) {
                return vp.m[r] * v.x + vp.m[4 + r] * v.y + vp.m[8 + r] * v.z + vp.m[12 + r];
            };
            // As deep as its nearest side, so the Sim's own body doesn't
            // cover it but what stands before the Sim does.
            const gfx::Vec3 front = p - ahead * (radius * kBody / along);
            const float middle = row(3, p), nearest = row(3, front);
            if (middle <= 1e-4f || nearest <= 1e-4f) continue;
            const Shown shown{(row(0, p) / middle * 0.5f + 0.5f) * static_cast<float>(width),
                (row(1, p) / middle * 0.5f + 0.5f) * static_cast<float>(height), radius * magnified / middle,
                std::clamp(row(2, front) / nearest, -1.0f, 1.0f)};
            if (shown.x + shown.radius < 0 || shown.x - shown.radius > static_cast<float>(width) || shown.y + shown.radius < 0 ||
                shown.y - shown.radius > static_cast<float>(height)) {
                continue;
            }
            on_screen.push_back(shown);
            largest = std::max(largest, shown.radius);
        }
        if (on_screen.empty()) continue;
        if (!prepare_mosaic(width, height)) return;

        // Every spot of a Sim in the same squares, from the scene without any.
        const float square = std::max(3.0f, largest / 3.5f);
        const MosaicPass& m = m_mosaic;
        gl::UseProgram(m.program);
        gl::Uniform1i(gl::GetUniformLocation(m.program, "u_scene"), 0);
        gl::Uniform2f(gl::GetUniformLocation(m.program, "u_corner"), on_screen[0].x, on_screen[0].y);
        gl::Uniform1f(gl::GetUniformLocation(m.program, "u_square"), square);
        gl::ActiveTexture(gl::TEXTURE0);
        gl::BindTexture(gl::TEXTURE_2D, m.scene);
        gl::BindVertexArray(m.vao);
        gl::Enable(gl::DEPTH_TEST);
        gl::DepthFunc(gl::LEQUAL);
        gl::DepthMask(gl::FALSE_);
        gl::Disable(gl::CULL_FACE);
        gl::Disable(gl::BLEND);
        for (const Shown& spot : on_screen) {
            const auto across = [](float v, int size) { return v / static_cast<float>(size) * 2 - 1; };
            const float reach = spot.radius + square;
            gl::Uniform4f(gl::GetUniformLocation(m.program, "u_rect"), across(spot.x - reach, width), across(spot.y - reach, height),
                across(spot.x + reach, width), across(spot.y + reach, height));
            gl::Uniform4f(gl::GetUniformLocation(m.program, "u_spot"), spot.x, spot.y, spot.radius, 0);
            gl::Uniform1f(gl::GetUniformLocation(m.program, "u_depth"), spot.depth);
            gl::DrawArrays(gl::TRIANGLE_STRIP, 0, 4);
        }
        gl::DepthMask(gl::TRUE_);
        gl::BindVertexArray(0);
        gl::BindTexture(gl::TEXTURE_2D, 0);
        gl::UseProgram(0);
    }
}

} // namespace genie

// Mirrors on lots: the room reflected in their glass.
//
// The game draws what a mirror sees as a second picture of the scene, taken
// from the camera reflected in the mirror's plane, and shows it on the glass.
// genie does the same for the open lot's mirrors (as Create a Sim does for its
// standing mirror), when the Graphics options' Reflections are on. With them
// off, a mirror's glass is drawn as the plain grey surface its material gives.

#include "app/neighborhood_view.h"

#include "core/log.h"
#include "gfx/gl.h"
#include "gfx/renderer2d.h"

#include <algorithm>
#include <cmath>

namespace genie {

namespace {

// At most this many mirrors reflect at once (the nearest the camera that
// it can see): each is the lot drawn once more.
constexpr size_t kMaxReflectingMirrors = 3;

const char* kLotMirrorVS = R"(#version 450 core
layout(location = 0) in vec3 position;
uniform mat4 u_vp;
void main() { gl_Position = u_vp * vec4(position, 1.0); }
)";

// The reflection was drawn for the same pixels the glass covers, so it is
// read where the glass is on the screen.
const char* kLotMirrorFS = R"(#version 450 core
uniform sampler2D u_reflection;
uniform vec2 u_size;
out vec4 color;
void main()
{
    vec3 c = texture(u_reflection, clamp(gl_FragCoord.xy / u_size, vec2(0.0), vec2(1.0))).rgb;
    color = vec4(c * 0.88 + vec3(0.03, 0.035, 0.04), 1.0);
}
)";

// The camera's space to scene space (the scene is mirrored along one ground
// axis on its way to the camera).
gfx::Vec3 to_scene_space(const gfx::Vec3& v) { return {v.x, v.y, -v.z}; }

std::string lower_copy(std::string s)
{
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

gfx::Vec3 transform_point(const gfx::Mat4& m, const gfx::Vec3& p)
{
    const float* a = m.m;
    return {a[0] * p.x + a[4] * p.y + a[8] * p.z + a[12], a[1] * p.x + a[5] * p.y + a[9] * p.z + a[13],
        a[2] * p.x + a[6] * p.y + a[10] * p.z + a[14]};
}

} // namespace

void NeighborhoodView::note_mirror(int id, const Model& model)
{
    if (id < 0) return;
    // A mirror's glass: a flat, upright part. The game's mirrors name it
    // ("simple_mirror_reflection", "mirror", ...); an object named for a
    // mirror whose parts don't say falls back to its largest flat upright part.
    const std::string object = lower_copy(model.name);
    const bool mirror_object = object.find("mirror") != std::string::npos;
    struct Fit {
        int mesh = -1;
        float score = 0;
        gfx::Vec3 center, normal;
        float lo[3] = {}, hi[3] = {};
        float w0 = 0, w1 = 0;
    } best;
    std::string parts;
    for (size_t k = 0; k < model.meshes.size(); ++k) {
        const ModelMesh& mesh = model.meshes[k];
        if (mesh.indices.size() < 3 || !mesh.material.visible || mesh.material.night_only) continue;
        const std::string part = lower_copy(mesh.part), geometry = lower_copy(mesh.geometry);
        if (mirror_object) parts += (parts.empty() ? "" : ", ") + mesh.part;
        if (part.find("shadow") != std::string::npos) continue;
        auto has = [&](const char* w) { return part.find(w) != std::string::npos || geometry.find(w) != std::string::npos; };
        const bool named = has("mirror") || has("reflect");
        if (!mirror_object && !named) continue;
        // The part's plane, from its triangles (each turned to face the way
        // the first does, so a sheet's two layers don't cancel out).
        auto at = [&](uint32_t i) {
            const float* v = &mesh.vertices[static_cast<size_t>(i) * 8];
            return gfx::Vec3{v[0], v[1], v[2]};
        };
        gfx::Vec3 sum, centroid, first;
        float area = 0;
        bool have_first = false;
        for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
            const gfx::Vec3 a = at(mesh.indices[i]), b = at(mesh.indices[i + 1]), c = at(mesh.indices[i + 2]);
            gfx::Vec3 n = gfx::cross(b - a, c - a); // twice the area, facing
            const float twice = std::sqrt(gfx::dot(n, n));
            if (twice < 1e-9f) continue;
            if (!have_first) first = n, have_first = true;
            if (gfx::dot(n, first) < 0) n = n * -1;
            sum = sum + n;
            centroid = centroid + (a + b + c) * (twice / 3);
            area += twice;
        }
        if (area <= 0 || gfx::dot(sum, sum) < 1e-12f) continue;
        const gfx::Vec3 n = gfx::normalize(sum);
        const gfx::Vec3 c = centroid * (1 / area);
        if (std::abs(n.z) > 0.5f) continue; // lying flat (Z is up): a shelf or a top, not a mirror
        // How flat it is, and how wide across its plane.
        const gfx::Vec3 u = gfx::normalize(gfx::cross({0, 0, 1}, n));
        const gfx::Vec3 w = gfx::cross(n, u);
        float off = 0, ulo = 1e9f, uhi = -1e9f, wlo = 1e9f, whi = -1e9f;
        float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
        for (uint32_t i : mesh.indices) {
            const gfx::Vec3 p = at(i), d = p - c;
            off = std::max(off, std::abs(gfx::dot(d, n)));
            ulo = std::min(ulo, gfx::dot(d, u)), uhi = std::max(uhi, gfx::dot(d, u));
            wlo = std::min(wlo, gfx::dot(d, w)), whi = std::max(whi, gfx::dot(d, w));
            const float xyz[3] = {p.x, p.y, p.z};
            for (int a = 0; a < 3; ++a) lo[a] = std::min(lo[a], xyz[a]), hi[a] = std::max(hi[a], xyz[a]);
        }
        const float w0 = uhi - ulo, w1 = whi - wlo, narrow = std::min(w0, w1);
        if (narrow < 0.1f || off > 0.03f || off > narrow * 0.1f) continue;
        float weight = has("reflect") ? 100.0f : has("mirror") ? 30.0f : has("glass") ? 10.0f : 1.0f;
        if (has("back") || has("frame")) weight *= 0.1f; // a mirror's back, not its face
        const float score = (area / 2) * weight;
        if (score > best.score) {
            best.mesh = static_cast<int>(k);
            best.score = score;
            best.center = c;
            best.normal = n;
            std::copy(lo, lo + 3, best.lo);
            std::copy(hi, hi + 3, best.hi);
            best.w0 = w0;
            best.w1 = w1;
        }
    }
    if (best.mesh < 0) {
        if (mirror_object) log::info("Mirror {}: no flat glass found to reflect on (parts: {})", model.name, parts);
        return;
    }
    const ModelMesh& mesh = model.meshes[static_cast<size_t>(best.mesh)];
    MirrorGlass g;
    g.triangles.reserve(mesh.indices.size() * 3);
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        for (int c = 0; c < 3; ++c) {
            const float* v = &mesh.vertices[static_cast<size_t>(mesh.indices[i + static_cast<size_t>(c)]) * 8];
            g.triangles.insert(g.triangles.end(), {v[0], v[1], v[2]});
        }
    }
    g.center = best.center;
    g.normal = best.normal;
    std::copy(best.lo, best.lo + 3, g.bounds.begin());
    std::copy(best.hi, best.hi + 3, g.bounds.begin() + 3);
    log::info("Mirror {}: reflects on its \"{}\" ({:.2f} x {:.2f}; parts: {})", model.name, mesh.part, best.w0, best.w1, parts);
    m_mirror_glass[id] = std::move(g);
}

bool NeighborhoodView::prepare_lot_mirror(int width, int height)
{
    LotMirrorPass& m = m_lot_mirror;
    if (m.failed || width <= 0 || height <= 0) return false;
    if (!m.program) {
        std::string error;
        m.program = gfx::compile_program(kLotMirrorVS, kLotMirrorFS, error);
        if (!m.program) {
            log::warn("Mirrors: no reflections: {}", error);
            m.failed = true;
            return false;
        }
        gl::GenVertexArrays(1, &m.vao);
        gl::GenBuffers(1, &m.vbo);
        gl::BindVertexArray(m.vao);
        gl::BindBuffer(gl::ARRAY_BUFFER, m.vbo);
        gl::EnableVertexAttribArray(0);
        gl::VertexAttribPointer(0, 3, gl::FLOAT, gl::FALSE_, 3 * sizeof(float), nullptr);
        gl::BindVertexArray(0);
        gl::GenFramebuffers(1, &m.framebuffer);
        gl::GenTextures(1, &m.color);
        gl::GenRenderbuffers(1, &m.depth);
    }
    if (m.width != width || m.height != height) {
        m.width = width;
        m.height = height;
        gl::BindTexture(gl::TEXTURE_2D, m.color);
        gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<GLint>(gl::RGBA8), width, height, 0, gl::RGBA, gl::UNSIGNED_BYTE, nullptr);
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, static_cast<GLint>(gl::LINEAR));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, static_cast<GLint>(gl::LINEAR));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<GLint>(gl::CLAMP_TO_EDGE));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<GLint>(gl::CLAMP_TO_EDGE));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAX_LEVEL, 0);
        gl::BindTexture(gl::TEXTURE_2D, 0);
        gl::BindRenderbuffer(gl::RENDERBUFFER, m.depth);
        gl::RenderbufferStorage(gl::RENDERBUFFER, gl::DEPTH_COMPONENT24, width, height);
        gl::BindRenderbuffer(gl::RENDERBUFFER, 0);
        gl::BindFramebuffer(gl::FRAMEBUFFER, m.framebuffer);
        gl::FramebufferTexture2D(gl::FRAMEBUFFER, gl::COLOR_ATTACHMENT0, gl::TEXTURE_2D, m.color, 0);
        gl::FramebufferRenderbuffer(gl::FRAMEBUFFER, gl::DEPTH_ATTACHMENT, gl::RENDERBUFFER, m.depth);
        const bool complete = gl::CheckFramebufferStatus(gl::FRAMEBUFFER) == gl::FRAMEBUFFER_COMPLETE;
        gl::BindFramebuffer(gl::FRAMEBUFFER, 0);
        if (!complete) {
            log::warn("Mirrors: no reflections: their picture can't be drawn to");
            release_lot_mirror();
            m.failed = true;
            return false;
        }
    }
    return true;
}

void NeighborhoodView::release_lot_mirror()
{
    LotMirrorPass& m = m_lot_mirror;
    if (m.framebuffer) gl::DeleteFramebuffers(1, &m.framebuffer);
    if (m.color) gl::DeleteTextures(1, &m.color);
    if (m.depth) gl::DeleteRenderbuffers(1, &m.depth);
    if (m.vbo) gl::DeleteBuffers(1, &m.vbo);
    if (m.vao) gl::DeleteVertexArrays(1, &m.vao);
    if (m.program) gl::DeleteProgram(m.program);
    m.framebuffer = m.color = m.depth = m.vbo = m.vao = m.program = 0;
    m.width = m.height = 0;
}

void NeighborhoodView::draw_lot_mirrors(const gfx::Mat4& vp, int width, int height, const std::vector<gfx::PointLight>& all_lamps)
{
    if (!m_reflections || m_selected < 0 || m_mirror_glass.empty()) return;
    const gfx::Vec3 eye = to_scene_space(m_camera.eye()); // the camera in scene space

    // The mirrors the camera sees the front of, nearest first.
    struct Seen {
        size_t instance;
        const MirrorGlass* glass;
        gfx::Vec3 center, normal;
        float scale, distance;
    };
    std::vector<Seen> seen;
    for (size_t i = m_lot_contents_start; i < m_instances.size(); ++i) {
        const gfx::ModelInstance& inst = m_instances[i];
        if (!inst.visible) continue;
        auto it = m_mirror_glass.find(inst.model);
        if (it == m_mirror_glass.end()) continue;
        const MirrorGlass& g = it->second;
        if (!gfx::ModelRenderer::box_on_screen(vp * inst.world, g.bounds.data())) continue;
        const gfx::Vec3 c = transform_point(inst.world, g.center);
        gfx::Vec3 n = transform_point(inst.world, g.center + g.normal) - c;
        const float scale = std::sqrt(gfx::dot(n, n));
        if (scale < 1e-6f) continue;
        n = n * (1 / scale);
        float side = gfx::dot(n, eye - c);
        if (side < 0) n = n * -1, side = -side;
        if (side < 0.01f * scale) continue; // edge on
        seen.push_back({i, &g, c, n, scale, std::sqrt(gfx::dot(eye - c, eye - c))});
    }
    if (seen.empty() || !prepare_lot_mirror(width, height)) return;
    std::sort(seen.begin(), seen.end(), [](const Seen& a, const Seen& b) { return a.distance < b.distance; });
    if (seen.size() > kMaxReflectingMirrors) seen.resize(kMaxReflectingMirrors);

    const gfx::Lighting& light = m_lighting;
    for (const Seen& s : seen) {
        const gfx::Vec3 n = s.normal;
        const float d = gfx::dot(n, s.center);
        // Everything seen in it is the scene reflected in its plane...
        gfx::Mat4 reflect;
        const float nn[3] = {n.x, n.y, n.z};
        for (int col = 0; col < 3; ++col) {
            for (int row = 0; row < 3; ++row) reflect.m[col * 4 + row] = (col == row ? 1.0f : 0.0f) - 2 * nn[row] * nn[col];
        }
        for (int row = 0; row < 3; ++row) reflect.m[12 + row] = 2 * d * nn[row];
        gfx::Mat4 m = vp * reflect;
        // ...in front of the glass only: the near plane moved onto it (a
        // little into the room), so the wall it hangs on and what's behind
        // that don't show.
        const float plane[4] = {n.x, n.y, n.z, -(d + 0.02f * s.scale)};
        const gfx::Mat4 inv = m.inverse();
        float clip[4];
        for (int i = 0; i < 4; ++i) {
            clip[i] = 0;
            for (int j = 0; j < 4; ++j) clip[i] += inv.m[i * 4 + j] * plane[j];
        }
        const float corner[4] = {clip[0] < 0 ? -1.0f : 1.0f, clip[1] < 0 ? -1.0f : 1.0f, 1, 1};
        float q[4];
        for (int row = 0; row < 4; ++row) {
            q[row] = 0;
            for (int k = 0; k < 4; ++k) q[row] += inv.m[k * 4 + row] * corner[k];
        }
        float wq = 0, pq = 0;
        for (int k = 0; k < 4; ++k) wq += m.m[k * 4 + 3] * q[k], pq += plane[k] * q[k];
        if (std::abs(pq) > 1e-9f) {
            const float scale = 2 * wq / pq;
            for (int k = 0; k < 4; ++k) m.m[k * 4 + 2] = plane[k] * scale - m.m[k * 4 + 3];
        }

        // The reflection, with the mirror itself left out.
        const std::vector<gfx::PointLight> lamps = nearest_lamps(all_lamps, s.center);
        gl::BindFramebuffer(gl::FRAMEBUFFER, m_lot_mirror.framebuffer);
        gl::Viewport(0, 0, width, height);
        gl::ClearColor(light.sky.x, light.sky.y, light.sky.z, 1.0f);
        gl::Clear(gl::COLOR_BUFFER_BIT | gl::DEPTH_BUFFER_BIT);
        gl::FrontFace(gl::CW); // a reflection turns every triangle over
        m_terrain.draw_ground(m, light, lamps);
        m_lot_terrain.draw_ground(m, m_lot_world, light, lamps);
        gfx::ModelInstance& self = m_instances[s.instance];
        const bool was_visible = self.visible;
        self.visible = false;
        m_model_renderer.draw(m, m_instances, light, lamps);
        self.visible = was_visible;
        gl::FrontFace(gl::CCW);
        gl::BindFramebuffer(gl::FRAMEBUFFER, 0);
        gl::Viewport(0, 0, width, height);

        // The glass shows it, over its own surface.
        const gfx::Mat4& world = self.world;
        const std::vector<float>& t = s.glass->triangles;
        std::vector<float> data(t.size());
        // Lifted a few millimetres off the glass, toward the camera: the
        // mirror's own glass (often two layers, front and back) lies in the
        // same place, and depth offsets alone leave them flickering at a
        // distance, where the depth buffer can't tell them apart.
        const gfx::Vec3 lift = s.normal * (0.006f * s.scale);
        for (size_t v = 0; v + 2 < t.size(); v += 3) {
            const gfx::Vec3 p = transform_point(world, {t[v], t[v + 1], t[v + 2]}) + lift;
            data[v] = p.x, data[v + 1] = p.y, data[v + 2] = p.z;
        }
        LotMirrorPass& mp = m_lot_mirror;
        gl::UseProgram(mp.program);
        gl::UniformMatrix4fv(gl::GetUniformLocation(mp.program, "u_vp"), 1, gl::FALSE_, vp.m);
        gl::Uniform1i(gl::GetUniformLocation(mp.program, "u_reflection"), 0);
        gl::Uniform2f(gl::GetUniformLocation(mp.program, "u_size"), static_cast<float>(width), static_cast<float>(height));
        gl::ActiveTexture(gl::TEXTURE0);
        gl::BindTexture(gl::TEXTURE_2D, mp.color);
        gl::BindVertexArray(mp.vao);
        gl::BindBuffer(gl::ARRAY_BUFFER, mp.vbo);
        gl::BufferData(gl::ARRAY_BUFFER, static_cast<GLsizeiptr>(data.size() * sizeof(float)), data.data(), gl::STREAM_DRAW);
        gl::Enable(gl::DEPTH_TEST);
        gl::DepthFunc(gl::LEQUAL);
        gl::DepthMask(gl::TRUE_);
        gl::Disable(gl::CULL_FACE);
        gl::Disable(gl::BLEND);
        // On the glass's own surface: drawn a little nearer so the two don't
        // take turns showing.
        gl::Enable(gl::POLYGON_OFFSET_FILL);
        gl::PolygonOffset(-2.0f, -8.0f);
        gl::DrawArrays(gl::TRIANGLES, 0, static_cast<GLsizei>(data.size() / 3));
        gl::Disable(gl::POLYGON_OFFSET_FILL);
        gl::PolygonOffset(0.0f, 0.0f);
        gl::BindVertexArray(0);
        gl::BindTexture(gl::TEXTURE_2D, 0);
        gl::UseProgram(0);
    }
}

} // namespace genie

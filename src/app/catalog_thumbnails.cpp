// Buy mode's catalog pictures.
//
// The game keeps the pictures it draws of objects in a cache
// (Thumbnails/ObjectThumbnails.package), but keyed in a way that can't be
// matched to the objects, so genie draws its own the same way: each object's
// model, without its shadows, from the front left and a little above, lit
// from the upper left, on a see-through background.

#include "app/neighborhood_view.h"

#include "core/log.h"
#include "gfx/gl.h"

#include <algorithm>
#include <cmath>

namespace genie {

NeighborhoodView::~NeighborhoodView()
{
    if (m_thumb_fbo) gl::DeleteFramebuffers(1, &m_thumb_fbo);
    release_lot_mirror();
    release_mosaic();
    if (m_thumb_color) gl::DeleteTextures(1, &m_thumb_color);
    if (m_thumb_depth) gl::DeleteRenderbuffers(1, &m_thumb_depth);
}

bool NeighborhoodView::render_thumbnail(const std::string& model, int size, std::vector<uint8_t>& rgba)
{
    if (model.empty() || size <= 0) return false;
    // The model without its shadows, which the catalog leaves out.
    auto found = m_thumb_models.find(model);
    if (found == m_thumb_models.end()) {
        std::pair<int, std::array<float, 6>> entry{-1, {}};
        std::string error;
        if (auto full = m_models.load(model + "_cres", error)) {
            Model trimmed = *full;
            trimmed.meshes.clear();
            std::array<float, 6> b{1e9f, 1e9f, 1e9f, -1e9f, -1e9f, -1e9f};
            for (const ModelMesh& mesh : full->meshes) {
                std::string part = mesh.part;
                for (char& c : part) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                const auto& mt = mesh.material;
                const bool dark = mt.diffuse[0] < 0.05f && mt.diffuse[1] < 0.05f && mt.diffuse[2] < 0.05f;
                if (part.find("shadow") != std::string::npos || mt.night_only || (mt.blend != ModelMaterial::Blend::None && dark)) continue;
                trimmed.meshes.push_back(mesh);
                for (uint32_t i : mesh.indices) {
                    const float* v = &mesh.vertices[static_cast<size_t>(i) * 8];
                    for (int a = 0; a < 3; ++a) {
                        b[a] = std::min(b[a], v[a]);
                        b[a + 3] = std::max(b[a + 3], v[a]);
                    }
                }
            }
            if (!trimmed.meshes.empty() && b[0] <= b[3]) entry = {m_model_renderer.add(trimmed), b};
        } else {
            log::debug("Catalog picture: {}", error);
        }
        found = m_thumb_models.emplace(model, entry).first;
    }
    const int id = found->second.first;
    if (id < 0) return false;
    const auto& b = found->second.second;

    // The offscreen target, twice the size asked for: the picture is
    // shrunk to smooth its edges.
    const int big = size * 2;
    if (m_thumb_size != big) {
        if (!m_thumb_fbo) {
            gl::GenFramebuffers(1, &m_thumb_fbo);
            gl::GenTextures(1, &m_thumb_color);
            gl::GenRenderbuffers(1, &m_thumb_depth);
        }
        gl::BindTexture(gl::TEXTURE_2D, m_thumb_color);
        gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<GLint>(gl::RGBA8), big, big, 0, gl::RGBA, gl::UNSIGNED_BYTE, nullptr);
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, static_cast<GLint>(gl::NEAREST));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, static_cast<GLint>(gl::NEAREST));
        gl::BindRenderbuffer(gl::RENDERBUFFER, m_thumb_depth);
        gl::RenderbufferStorage(gl::RENDERBUFFER, gl::DEPTH_COMPONENT24, big, big);
        gl::BindFramebuffer(gl::FRAMEBUFFER, m_thumb_fbo);
        gl::FramebufferTexture2D(gl::FRAMEBUFFER, gl::COLOR_ATTACHMENT0, gl::TEXTURE_2D, m_thumb_color, 0);
        gl::FramebufferRenderbuffer(gl::FRAMEBUFFER, gl::DEPTH_ATTACHMENT, gl::RENDERBUFFER, m_thumb_depth);
        const bool complete = gl::CheckFramebufferStatus(gl::FRAMEBUFFER) == gl::FRAMEBUFFER_COMPLETE;
        gl::BindFramebuffer(gl::FRAMEBUFFER, 0);
        if (!complete) {
            log::warn("Catalog pictures: offscreen target unavailable");
            return false;
        }
        m_thumb_size = big;
    }

    // The camera, in the model's own Z-up space: from the front (objects
    // face their +Y), a little to one side and above, far enough back for
    // the whole object to fit.
    const gfx::Vec3 center{(b[0] + b[3]) / 2, (b[1] + b[4]) / 2, (b[2] + b[5]) / 2};
    const float rx = (b[3] - b[0]) / 2, ry = (b[4] - b[1]) / 2, rz = (b[5] - b[2]) / 2;
    const float radius = std::max(0.05f, std::sqrt(rx * rx + ry * ry + rz * rz));
    const float fov = 0.5f;
    const gfx::Vec3 dir = gfx::normalize(gfx::Vec3{-0.55f, 1.0f, 0.62f});
    const float distance = radius / std::sin(fov / 2) * 0.92f;
    const gfx::Vec3 eye{center.x + dir.x * distance, center.y + dir.y * distance, center.z + dir.z * distance};
    const gfx::Mat4 vp = gfx::Mat4::perspective(fov, 1.0f, distance * 0.1f, distance * 3) * gfx::Mat4::look_at(eye, center, {0, 0, 1});
    gfx::Lighting light;
    light.direction = gfx::normalize(gfx::Vec3{-0.4f, -0.6f, 0.9f});
    light.sun = {0.6f, 0.6f, 0.6f};
    light.ambient = {0.55f, 0.55f, 0.55f};
    gfx::ModelInstance inst;
    inst.model = id;

    gl::BindFramebuffer(gl::FRAMEBUFFER, m_thumb_fbo);
    gl::Viewport(0, 0, big, big);
    gl::Disable(gl::SCISSOR_TEST);
    gl::ClearColor(0, 0, 0, 0);
    gl::Clear(gl::COLOR_BUFFER_BIT | gl::DEPTH_BUFFER_BIT);
    // (The scene is mirrored on its way to the camera, which turns every
    // triangle over; this isn't.)
    gl::FrontFace(gl::CW);
    m_model_renderer.draw(vp, {inst}, light);
    gl::FrontFace(gl::CCW);
    std::vector<uint8_t> pixels(static_cast<size_t>(big) * big * 4);
    std::vector<float> depth(static_cast<size_t>(big) * big);
    gl::PixelStorei(gl::PACK_ALIGNMENT, 1);
    gl::ReadPixels(0, 0, big, big, gl::RGBA, gl::UNSIGNED_BYTE, pixels.data());
    gl::ReadPixels(0, 0, big, big, gl::DEPTH_COMPONENT, gl::FLOAT, depth.data());
    gl::BindFramebuffer(gl::FRAMEBUFFER, 0);

    // Solid surfaces are fully covered whatever their texture's alpha; see-
    // through ones (glass) keep theirs. Then 2x2 pixels become one, with
    // colors weighted by coverage, top row first.
    for (size_t i = 0; i < depth.size(); ++i) {
        if (depth[i] < 1.0f) pixels[i * 4 + 3] = 255;
    }
    rgba.assign(static_cast<size_t>(size) * size * 4, 0);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            float c[3] = {0, 0, 0}, a = 0;
            for (int dy = 0; dy < 2; ++dy) {
                for (int dx = 0; dx < 2; ++dx) {
                    const size_t s = (static_cast<size_t>(big - 1 - (y * 2 + dy)) * big + static_cast<size_t>(x * 2 + dx)) * 4;
                    const float w = pixels[s + 3] / 255.0f;
                    for (int k = 0; k < 3; ++k) c[k] += pixels[s + k] * w;
                    a += w;
                }
            }
            uint8_t* o = &rgba[(static_cast<size_t>(y) * size + x) * 4];
            if (a > 0) {
                for (int k = 0; k < 3; ++k) o[k] = static_cast<uint8_t>(std::clamp(c[k] / a, 0.0f, 255.0f));
            }
            o[3] = static_cast<uint8_t>(std::clamp(a / 4 * 255.0f, 0.0f, 255.0f));
        }
    }
    return true;
}

} // namespace genie

namespace genie {

bool NeighborhoodView::texture_thumbnail(const std::string& texture, int size, std::vector<uint8_t>& rgba)
{
    if (texture.empty() || size <= 0) return false;
    std::vector<uint8_t> tex;
    int w = 0, h = 0;
    std::string error;
    if (!m_models.load_texture(texture + "_txtr", tex, w, h, error) || w <= 0 || h <= 0) {
        log::debug("Catalog picture for {}: {}", texture, error);
        return false;
    }
    // The middle square, box-filtered down, opaque.
    const int side = std::min(w, h);
    const int x0 = (w - side) / 2, y0 = (h - side) / 2;
    rgba.assign(static_cast<size_t>(size) * size * 4, 255);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const int sx0 = x0 + x * side / size, sx1 = std::max(sx0 + 1, x0 + (x + 1) * side / size);
            const int sy0 = y0 + y * side / size, sy1 = std::max(sy0 + 1, y0 + (y + 1) * side / size);
            unsigned sum[3] = {0, 0, 0}, n = 0;
            for (int sy = sy0; sy < sy1 && sy < h; ++sy) {
                for (int sx = sx0; sx < sx1 && sx < w; ++sx) {
                    const uint8_t* t = &tex[(static_cast<size_t>(sy) * w + sx) * 4];
                    for (int k = 0; k < 3; ++k) sum[k] += t[k];
                    ++n;
                }
            }
            uint8_t* o = &rgba[(static_cast<size_t>(y) * size + x) * 4];
            for (int k = 0; k < 3; ++k) o[k] = static_cast<uint8_t>(n ? sum[k] / n : 0);
        }
    }
    return true;
}

bool NeighborhoodView::material_thumbnail(const std::string& material, bool wall, int size, std::vector<uint8_t>& rgba)
{
    if (material.empty() || size <= 0) return false;
    auto m = m_models.shared_material(material);
    if (!m || m->texture.empty()) return false;
    std::vector<uint8_t> tex;
    int w = 0, h = 0;
    std::string error;
    if (!m_models.load_texture(m->texture, tex, w, h, error) || w <= 0 || h <= 0) {
        log::debug("Catalog picture for {}: {}", material, error);
        return false;
    }
    // The biggest square: a floor's whole tile, the top of a wall (the
    // part over a Sim's head, as the game shows it).
    const int side = std::min(w, h);
    const int x0 = (w - side) / 2, y0 = wall ? 0 : (h - side) / 2;
    rgba.assign(static_cast<size_t>(size) * size * 4, 0);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            // Box-filter the texels each output pixel covers.
            const int sx0 = x0 + x * side / size, sx1 = std::max(sx0 + 1, x0 + (x + 1) * side / size);
            const int sy0 = y0 + y * side / size, sy1 = std::max(sy0 + 1, y0 + (y + 1) * side / size);
            unsigned sum[4] = {0, 0, 0, 0}, n = 0;
            for (int sy = sy0; sy < sy1 && sy < h; ++sy) {
                for (int sx = sx0; sx < sx1 && sx < w; ++sx) {
                    const uint8_t* t = &tex[(static_cast<size_t>(sy) * w + sx) * 4];
                    for (int k = 0; k < 4; ++k) sum[k] += t[k];
                    ++n;
                }
            }
            uint8_t* o = &rgba[(static_cast<size_t>(y) * size + x) * 4];
            for (int k = 0; k < 3; ++k) o[k] = static_cast<uint8_t>(n ? sum[k] / n : 0);
            // Coverings are opaque; their alpha holds other things.
            o[3] = 255;
            for (int k = 0; k < 3; ++k) o[k] = static_cast<uint8_t>(std::min(255.0f, o[k] * m->diffuse[k]));
        }
    }
    return true;
}

} // namespace genie

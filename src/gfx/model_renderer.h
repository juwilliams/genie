#pragma once

#include "content/model.h"
#include "gfx/math.h"

#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace genie::gfx {

// One placed copy of an uploaded model. `world` maps the model's own space
// (the game's Z-up coordinates) to view space.
struct ModelInstance {
    int model = -1;
    Mat4 world;
    float highlight = 0; // 0..1, brightens the model (hover/selection)
    bool visible = true;
    bool ground_only = false; // draw only ground-layer parts (a lot imposter's ground in the lot view)
};

// Draws static scenegraph models with a single directional light. Opaque and
// alpha-tested meshes are drawn first, then blended ones.
class ModelRenderer {
public:
    // Loads a texture by name; `local` is the model's own package, if any.
    using TextureLoader = std::function<bool(const std::string& name, const DbpfPackage* local, std::vector<uint8_t>& rgba, int& w, int& h)>;

    ModelRenderer() = default;
    ~ModelRenderer();
    ModelRenderer(const ModelRenderer&) = delete;
    ModelRenderer& operator=(const ModelRenderer&) = delete;

    bool init(std::string& error);
    void set_texture_loader(TextureLoader loader) { m_loader = std::move(loader); }

    // Uploads a model and returns its id. `clamp` clamps texture coordinates.
    int add(const Model& model, bool clamp = false);
    void clear();

    void draw(const Mat4& view_proj, const std::vector<ModelInstance>& instances, const Vec3& light);

    size_t texture_count() const { return m_textures.size(); }
    size_t missing_texture_count() const { return m_missing_textures; }

private:
    struct Part {
        unsigned vao = 0, vbo = 0, ibo = 0;
        int index_count = 0;
        unsigned texture = 0;
        bool alpha_test = false;
        float alpha_ref = 0.5f;
        ModelMaterial::Blend blend = ModelMaterial::Blend::None;
        bool lighting = true;
        float diffuse[3] = {1, 1, 1};
        float alpha_multiplier = 1;
        int depth_bias = 0;
        bool cull = false;
    };
    struct Gpu {
        std::vector<Part> parts;
    };

    unsigned texture(const std::string& name, const DbpfPackage* local, bool clamp);
    void draw_parts(const std::vector<ModelInstance>& instances, bool blended);

    TextureLoader m_loader;
    unsigned m_program = 0;
    int m_u_vp = -1, m_u_world = -1, m_u_light = -1, m_u_alpha_ref = -1, m_u_textured = -1, m_u_diffuse = -1, m_u_alpha_mul = -1, m_u_lit = -1, m_u_highlight = -1;
    std::vector<Gpu> m_models;
    std::unordered_map<std::string, unsigned> m_textures;
    size_t m_missing_textures = 0;
};

} // namespace genie::gfx

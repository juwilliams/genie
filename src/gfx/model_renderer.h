#pragma once

#include "content/model.h"
#include "gfx/lamps.h"
#include "gfx/lighting.h"
#include "gfx/math.h"

#include <cstdint>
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
    float highlight = 0; // 0..1, brightens the model (hover/selection); below 0 tints it red
    float glow = 0;      // 0..1, lights itself: day or night it keeps its own color (the plumbob);
                         // above 1 it also shines, emissive, that many times brighter
    bool visible = true;
    bool ground_only = false; // draw only ground-layer parts (a lot imposter's ground in the lot view)
    float lamp = -1;          // how bright its light is, 0 (off) to 1, day or night; below 0 it comes on at night
    bool shadows = true;      // its drop shadows: off for a plate in a hand or on a table, where they'd be drawn over it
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

    // Whether any of a box (min xyz, max xyz) can be on screen, given the
    // matrix from the box's space to clip space. False only when the whole
    // box is beyond one side of the view.
    static bool box_on_screen(const Mat4& clip_from_box, const float box[6]);

    // Uploads a model and returns its id. `clamp` clamps texture coordinates.
    int add(const Model& model, bool clamp = false);
    void clear();
    // Frees one model's buffers; its id stays taken and draws nothing.
    void remove(int model);
    // Merges copies of models that never move or change into one model, drawn
    // with an identity `world`: parts with the same material become one draw.
    // Hidden copies are left out, and a copy that's `ground_only` adds only
    // its ground parts. Returns the new model's id, or -1 when there's nothing
    // to draw. Free it with remove().
    // `busy`, when given, is called after each model so long merges can let the window breathe.
    int add_merged(const std::vector<ModelInstance>& instances, const std::function<void()>& busy = {});
    // Replaces the vertices of mesh `mesh` of model `model` (same count and
    // layout as when it was added), for animated models.
    void update_vertices(int model, size_t mesh, const std::vector<float>& vertices);
    // The options' Shadows: Off leaves out the shadow meshes under objects and Sims.
    void set_show_shadows(bool show) { m_show_shadows = show; }
    // Marks a model as a Sim, lit by the Sim fill lights of the game's lighting.
    void set_sim(int model, bool sim = true)
    {
        if (model >= 0 && static_cast<size_t>(model) < m_models.size()) m_models[static_cast<size_t>(model)].sim = sim;
    }

    // `lamps` light lit surfaces near them at night.
    void draw(const Mat4& view_proj, const std::vector<ModelInstance>& instances, const Lighting& lighting,
        const LampGrid* lamps = nullptr);

    // What draw() did since the last call to take_stats(): instances looked
    // at, instances skipped as off screen, and draw calls made.
    struct Stats {
        size_t instances = 0;
        size_t culled = 0;
        size_t draws = 0;
    };
    Stats take_stats()
    {
        const Stats s = m_stats;
        m_stats = {};
        return s;
    }

    // Gives a texture (one the loader was asked for by this name) new pixels:
    // the picture on a TV. False if no model uses it yet.
    bool set_texture_pixels(const std::string& name, const std::vector<uint8_t>& rgba, int w, int h);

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
        bool vertex_alpha = false; // alpha in the first UV, no texture
        int depth_bias = 0;
        bool cull = false;
        bool blend_with_opaque = false; // blended, but drawn with the opaque parts
        bool night_only = false; // a lamp's glow: drawn at night only, or as the instance's `lamp` says
        // A sheet modelled as two layers in one place facing opposite ways (a
        // poster's front and back): each face shows only from the side its
        // normal faces, as the game's one-sided drawing shows it.
        bool one_sided = false;
        bool shadow = false;     // a drop shadow (a mesh named for one): left out with shadows off
        size_t mesh = 0;         // index in the model's meshes
        size_t vertex_floats = 0; // floats in the vertex buffer
        // Uniform values, worked out once when the model is added.
        float textured = 0;
        float lit = 1;
        float premul = 0;
    };
    struct Gpu {
        std::vector<Part> parts;
        // The model's box in its own space (min xyz, max xyz), grown when
        // animated vertices move outside it; used to skip off-screen copies.
        float bounds[6] = {0, 0, 0, 0, 0, 0};
        bool has_bounds = false;
        bool has_blended = false; // any part drawn in the blended pass
        bool has_opaque = false;  // any part drawn in the opaque pass
        bool sim = false;         // a Sim: lit by the game's Sim fill lights too
    };
    // The GL state draw_parts last set, so unchanged values aren't sent again.
    struct DrawState {
        unsigned vao = ~0u;
        unsigned texture = ~0u;
        float alpha_ref = -2, textured = -1, alpha_mul = -1, lit = -1, night_only = -1, premul = -1, highlight = -1, glow = -1, sim = -1, one_sided = -1;
        float diffuse[3] = {-1, -1, -1};
        int blend_func = -1;
        int bias = 0;
        int cull = 0; // the side hidden (gl::BACK, gl::FRONT), 0 for none
        bool blend_on = false;
    };
    static void grow_bounds(Gpu& gpu, const std::vector<float>& vertices);

    unsigned texture(const std::string& name, const DbpfPackage* local, bool clamp, ModelMaterial::Filter filter,
        const ModelImage* image = nullptr);
    void draw_parts(const std::vector<ModelInstance>& instances, bool blended, DrawState& state);

    TextureLoader m_loader;
    unsigned m_program = 0;
    int m_u_vp = -1, m_u_world = -1, m_u_alpha_ref = -1, m_u_textured = -1, m_u_diffuse = -1, m_u_alpha_mul = -1, m_u_lit = -1, m_u_highlight = -1;
    int m_u_eye = -1, m_u_one_sided = -1;
    int m_u_sim = -1, m_u_unlit = -1, m_u_night_only = -1, m_u_glow = -1, m_u_premul = -1;
    float m_night = 0;
    bool m_show_shadows = true;
    std::vector<Gpu> m_models;
    std::vector<uint8_t> m_shown; // per instance of the current draw: passed the screen test
    std::vector<size_t> m_order; // the blended pass's instances, farthest first
    Stats m_stats;
    std::unordered_map<std::string, unsigned> m_textures;
    size_t m_missing_textures = 0;
};

} // namespace genie::gfx

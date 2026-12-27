#pragma once

#include "content/resource_index.h"
#include "content/scenegraph.h"

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace genie {

// Surface settings taken from a material definition (TXMT).
// Pixels made at load time rather than read from a TXTR (a Sim's skin and
// clothes layered into one texture).
struct ModelImage {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> rgba;
};

struct ModelMaterial {
    std::string texture; // TXTR resource name (with _txtr), empty = untextured
    // When set, the texture's pixels; `texture` is then only a unique name for it.
    std::shared_ptr<const ModelImage> image;
    // Package holding the model's own (local-group) resources, searched for the
    // texture before the shared game packages. Null for shared models.
    const DbpfPackage* local = nullptr;
    bool alpha_test = false;
    float alpha_ref = 0.5f; // 0..1
    enum class Blend { None, Alpha, Additive, Premultiplied };
    Blend blend = Blend::None;
    bool visible = true; // false for "Null" materials (invisible helpers)
    bool lighting = true;
    float diffuse[3] = {1, 1, 1}; // multiplies the texture color
    float alpha_multiplier = 1;
    // Lot imposters: roof UVs come from the model-space position.
    bool position_uv = false;
    // Polygon offset steps toward the camera, for surfaces lying on other
    // surfaces: 1 = a lot's ground over the neighborhood terrain, 2 = a lot's
    // floors over its ground.
    int depth_bias = 0;
    // How the texture is sampled. The game draws a lot's imposter textures
    // (pictures of the lot rendered once, at one size) without mipmaps:
    // walls and slices point-sampled, roofs and ground bilinear and clamped.
    enum class Filter { Mipmapped, Bilinear, Point };
    Filter filter = Filter::Mipmapped;
    bool clamp_uv = false;
    // Blended (see `blend`) yet drawn with the opaque meshes, writing depth:
    // the game's imposter walls, alpha-tested and then blended with their
    // pre-multiplied edge alpha.
    bool blend_with_opaque = false;
    // Hide back faces, where the material says so (stdMatCullMode). Imposter
    // walls too: they are modelled as two layers facing opposite ways, and
    // drawing both makes them fight for depth and flicker.
    bool cull_back_faces = false;
    // "VertexAlpha" materials: see-through by the geometry's per-vertex
    // alpha. Untextured, so meshes carry that alpha in their first UV.
    bool vertex_alpha = false;
    // A lamp's glow or light cone: the game shows it only while the light
    // is on, at night.
    bool night_only = false;
};

// One drawable piece: interleaved position(3) normal(3) uv(2) in the
// model's own space (the game's Z-up coordinates).
struct ModelMesh {
    std::string part;     // the primitive's name in its geometry ("glass", "frame", ...)
    std::string geometry; // the geometry node it came from
    ModelMaterial material;
    std::vector<float> vertices;
    std::vector<uint32_t> indices;
    // The skeleton joint (bone id) each vertex follows, for moving an
    // object's parts (a door's leaf, a drawer): one entry when the whole mesh
    // follows one joint, empty when the geometry isn't skinned.
    std::vector<int16_t> joints;
    // Blend shapes: xyz offsets per vertex (in the model's space) that an
    // animation adds by a weight it keys under the morph's name ("expand":
    // a sink's water spreading to the basin's edges).
    struct Morph {
        std::string name;
        std::vector<float> deltas;
    };
    std::vector<Morph> morphs;
};

struct Model {
    std::string name;
    std::vector<ModelMesh> meshes;
    float bounds_min[3] = {0, 0, 0};
    float bounds_max[3] = {0, 0, 0};
    // Where each named transform node (a joint, or a slot such as
    // "slot_counter_std_0" that holds another object) sits in the model's
    // space, by lowercase name.
    std::unordered_map<std::string, sg::Transform> nodes;
    // The same nodes by their name's hash (CRC-32/MPEG-2 of the name as
    // the model spells it), as animations name them: to the key in `nodes`.
    std::unordered_map<uint32_t, std::string> node_hashes;
    // A sink's mask (a texture name, without "_txtr"): where it cuts the top
    // of the counter it sits in. Its alpha, read at the counter top's own
    // texture coordinates, is 0 where the hole is. Empty for other objects.
    std::string cutout;
    // A lamp's bulbs, where they sit. (Doorways, fridges and hot tubs have
    // lights of their own too, which nothing switches on: not kept.)
    std::vector<std::array<float, 3>> lights;
    // Swarm effects the model plays (its "EffectsList"): (slot node name,
    // effect name). The slot is a key of `nodes` once lowercased. A
    // neighborhood effect decoration's meshes only mark where it is.
    std::vector<std::pair<std::string, std::string>> effects;
    size_t triangle_count() const;
};

// How a TXMT material definition is drawn. `name` is the TXMT's name (without
// a "##0x...!" prefix): night-only light glows are recognised by it.
ModelMaterial material_from_definition(const sg::Block& block, const std::string& name);

// Builds static models from the game's scenegraph resources:
// CRES (node tree) -> SHPE (meshes + material binds) -> GMND -> GMDC geometry,
// with materials from TXMT. Results, including failures, are cached by name.
class ModelLibrary {
public:
    explicit ModelLibrary(const ResourceIndex& resources) : m_resources(resources) {}

    // `cres_name` is a resource name such as "foo_cres" in the scenegraph group.
    std::shared_ptr<const Model> load(const std::string& cres_name, std::string& error);

    // Loads a model whose resources live in one package under the local group,
    // such as a lot's "imposter_cres" (the lot as seen from the neighborhood).
    std::shared_ptr<const Model> load_local(const DbpfPackage& package, const std::string& cres_name, std::string& error);
    // One shape (SHPE, by name with "_shpe") on its own, in its own space: for
    // a CRES whose node tree can't be read whole.
    std::shared_ptr<const Model> load_shape(const std::string& shpe_name, std::string& error);

    // Decodes a scenegraph texture (following LIFO mips) to RGBA8, looking in
    // `local` first when given.
    // A material from the game's shared TXMTs by name (with or without
    // "_txmt"); nullopt if there is none.
    std::optional<ModelMaterial> shared_material(const std::string& name);
    // Materials the game makes as it runs, by lowercase name: a TV channel's
    // picture, lit by itself. Their texture is kLivePicture and the name,
    // black until it's given pixels.
    static constexpr std::string_view kLivePicture = "live:";
    void set_live_materials(const std::vector<std::string>& names) { m_live_materials = {names.begin(), names.end()}; }

    bool load_texture(const std::string& txtr_name, std::vector<uint8_t>& rgba, int& w, int& h, std::string& error,
        const DbpfPackage* local = nullptr) const;

private:
    struct Affine; // 3x4 transform
    bool add_collection(Model& model, const sg::Collection& c, uint32_t group, const Affine& parent, int depth, std::string& error);
    void add_tree(Model& model, const sg::Collection& c, const sg::Block& node, uint32_t group, const Affine& parent, int depth, std::string& error,
        int joint = -1);
    bool add_shape(Model& model, const ResourceKey& shape_key, const Affine& m, std::string& error, int joint = -1);
    ModelMaterial material(const std::string& name, uint32_t group);
    std::shared_ptr<const Model> load_with(const DbpfPackage* local, const std::string& cres_name, uint32_t group, std::string& error);
    std::optional<std::vector<uint8_t>> read(const ResourceKey& key, std::string& error, const DbpfPackage* local) const;
    std::optional<sg::Collection> read_collection(const ResourceKey& key, std::string& error) const;

    const ResourceIndex& m_resources;
    std::unordered_set<std::string> m_live_materials;
    const DbpfPackage* m_local = nullptr; // package for local-group keys during a load
    std::unordered_map<std::string, std::shared_ptr<const Model>> m_models;
    std::unordered_map<std::string, std::string> m_errors;
    std::unordered_map<std::string, ModelMaterial> m_materials;
};

} // namespace genie

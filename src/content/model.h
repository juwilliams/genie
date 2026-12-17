#pragma once

#include "content/resource_index.h"
#include "content/scenegraph.h"

#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace genie {

// Surface settings taken from a material definition (TXMT).
struct ModelMaterial {
    std::string texture; // TXTR resource name (with _txtr), empty = untextured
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
    // Hide back faces. Imposter walls are modelled as two layers facing
    // opposite ways; drawing both makes them fight for depth and flicker.
    bool cull_back_faces = false;
};

// One drawable piece: interleaved position(3) normal(3) uv(2) in the
// model's own space (the game's Z-up coordinates).
struct ModelMesh {
    ModelMaterial material;
    std::vector<float> vertices;
    std::vector<uint32_t> indices;
};

struct Model {
    std::string name;
    std::vector<ModelMesh> meshes;
    float bounds_min[3] = {0, 0, 0};
    float bounds_max[3] = {0, 0, 0};
    size_t triangle_count() const;
};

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

    // Decodes a scenegraph texture (following LIFO mips) to RGBA8, looking in
    // `local` first when given.
    // A material from the game's shared TXMTs by name (with or without
    // "_txmt"); nullopt if there is none.
    std::optional<ModelMaterial> shared_material(const std::string& name);

    bool load_texture(const std::string& txtr_name, std::vector<uint8_t>& rgba, int& w, int& h, std::string& error,
        const DbpfPackage* local = nullptr) const;

private:
    struct Affine; // 3x4 transform
    bool add_collection(Model& model, const sg::Collection& c, uint32_t group, const Affine& parent, int depth, std::string& error);
    void add_tree(Model& model, const sg::Collection& c, const sg::Block& node, uint32_t group, const Affine& parent, int depth, std::string& error);
    bool add_shape(Model& model, const ResourceKey& shape_key, const Affine& m, std::string& error);
    ModelMaterial material(const std::string& name, uint32_t group);
    std::shared_ptr<const Model> load_with(const DbpfPackage* local, const std::string& cres_name, uint32_t group, std::string& error);
    std::optional<std::vector<uint8_t>> read(const ResourceKey& key, std::string& error, const DbpfPackage* local) const;
    std::optional<sg::Collection> read_collection(const ResourceKey& key, std::string& error) const;

    const ResourceIndex& m_resources;
    const DbpfPackage* m_local = nullptr; // package for local-group keys during a load
    std::unordered_map<std::string, std::shared_ptr<const Model>> m_models;
    std::unordered_map<std::string, std::string> m_errors;
    std::unordered_map<std::string, ModelMaterial> m_materials;
};

} // namespace genie

#pragma once

#include "content/resource_key.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace genie {

namespace type_ids {
inline constexpr uint32_t ScenegraphPointLight = 0xC9C81BA9;
inline constexpr uint32_t ScenegraphSpotLight = 0xC9C81BAD;
inline constexpr uint32_t ScenegraphCres = 0xE519C933; // resource node tree (model root)
inline constexpr uint32_t ScenegraphShpe = 0xFC6EB1F7; // shape: meshes per LOD + material binds
inline constexpr uint32_t ScenegraphGmnd = 0x7BA3838C; // geometry node: points at a GMDC
inline constexpr uint32_t ScenegraphGmdc = 0xAC4F8687; // geometry data container: vertices/faces
inline constexpr uint32_t ScenegraphTxmt = 0x49596978; // material definition
} // namespace type_ids

namespace sg {

// Group value meaning "same group as the file that holds the link".
inline constexpr uint32_t kLocalGroup = 0xFFFFFFFF;

// Block type ids inside a scenegraph resource collection (RCOL).
namespace block {
inline constexpr uint32_t ResourceNode = 0xE519C933;
inline constexpr uint32_t ShapeRefNode = 0x65245517;
inline constexpr uint32_t TransformNode = 0x65246462;
inline constexpr uint32_t LightRefNode = 0x253D2018;
inline constexpr uint32_t ViewerRefNodeRecursive = 0x0C152B8E; // a mirror's reflection camera
inline constexpr uint32_t DataListExtension = 0x6A836D56;
inline constexpr uint32_t TagExtension = 0x9A809646;
inline constexpr uint32_t BoneDataExtension = 0xE9075BC5;
inline constexpr uint32_t Shape = 0xFC6EB1F7;
inline constexpr uint32_t GeometryNode = 0x7BA3838C;
inline constexpr uint32_t GeometryData = 0xAC4F8687;
inline constexpr uint32_t Material = 0x49596978;
} // namespace block

// Reference to another block in the same collection or to a file link.
struct Ref {
    enum class Kind : uint8_t { Null, Internal, External };
    Kind kind = Kind::Null;
    int32_t index = 0;
};

// Translation + rotation quaternion (x, y, z, w) in the game's Z-up space.
struct Transform {
    float t[3] = {0, 0, 0};
    float q[4] = {0, 0, 0, 1};
};

// Triangle mesh for one named primitive (material group) of a GMDC.
struct Primitive {
    std::string name;
    std::vector<float> positions; // xyz per vertex
    std::vector<float> normals;   // xyz per vertex (may be empty)
    std::vector<float> uvs;       // uv per vertex (may be empty)
    std::vector<float> alphas;    // vertex colour alpha (0..1) per vertex (may be empty)
    std::vector<uint32_t> indices;
    // Skinning, when the geometry has it: per vertex four skeleton bone ids
    // (-1 unused) and their weights.
    std::vector<int16_t> bones;
    std::vector<float> weights;
    // Geometry without skinning that moves with one joint as a whole (a
    // door's leaf), -1 when there is none.
    int16_t rigid_joint = -1;
    // Morph targets (blend shapes: a sink's water spreading to the basin's
    // edges as it fills): xyz offsets per vertex for each target, which is
    // named by its index in the geometry's morph list (Block::morph_names).
    struct Morph {
        uint32_t target = 0;
        std::vector<float> deltas;
    };
    std::vector<Morph> morphs;
};

// One parsed block. Only the fields relevant to its type are filled.
struct Block {
    uint32_t type = 0;
    std::string type_name;
    uint32_t version = 0;

    std::string name; // cSGResource name, or the node tag

    // Node blocks (resource node tree, transform node, shape/light ref node).
    bool has_transform = false;
    Transform transform;
    int32_t bone_id = -1; // cTransformNode: the skeleton joint it drives
    std::vector<Ref> children;
    std::vector<Ref> extensions; // node's extension blocks (bone data, data lists)

    Ref location;            // cResourceNode: external resource it stands for; cLightRefNode: its light
    std::vector<Ref> shapes; // cShapeRefNode

    // cShape
    std::vector<std::pair<uint32_t, std::string>> meshes;    // (lod, geometry node name)
    std::vector<std::pair<uint32_t, Ref>> mesh_links;        // (lod, file link): older shapes, such as a Sim's own face
    std::vector<std::pair<std::string, std::string>> bindings; // (primitive name, material name)

    Ref geometry; // cGeometryNode -> GMDC

    // cMaterialDefinition
    std::string material_type;
    std::vector<std::pair<std::string, std::string>> properties;
    std::vector<std::string> textures;

    // cBoneDataExtension: the joint's orientation (quaternion x, y, z, w),
    // which animated rotations are applied before.
    float joint_orientation[4] = {0, 0, 0, 1};

    // cGeometryDataContainer
    std::vector<Primitive> primitives;
    // Per skeleton joint, the transform from the geometry's space into that
    // joint's space as the geometry was bound (inverse bind pose).
    std::vector<Transform> bind_poses;
    // The morph targets its primitives use, by index: (blend group, name),
    // such as ("sink_waterblends", "expand"). Index 0 is none.
    std::vector<std::pair<std::string, std::string>> morph_names;

    const std::string* property(std::string_view key) const;
};

// A scenegraph resource collection: file links plus a list of blocks.
struct Collection {
    std::vector<ResourceKey> links;
    std::vector<Block> blocks;
    // False when parsing stopped at an unsupported block; `blocks` then holds
    // everything before it.
    bool complete = true;

    const Block* first(uint32_t block_type) const;
    // Resolves an external reference to a key, replacing a local group with `own_group`.
    std::optional<ResourceKey> link(const Ref& ref, uint32_t own_group) const;

    static std::optional<Collection> parse(std::span<const uint8_t> data, std::string& error);
};

// Strips a "##0x...!" style prefix from a scenegraph name.
std::string strip_name_prefix(const std::string& name);

} // namespace sg
} // namespace genie

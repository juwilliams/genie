#pragma once

#include "content/model.h"
#include "content/resource_index.h"
#include "content/scenegraph.h"
#include "content/sim_animation.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace genie {

namespace type_ids {
inline constexpr uint32_t SimAppearance = 0xAC598EAC;   // property set: age, gender, skin, outfit lists
inline constexpr uint32_t ResourceKeyList = 0xAC506764; // 3IDR: keys that property sets point into by index
inline constexpr uint32_t SkinEntry = 0xEBCF3E27;       // GZPS: one outfit or body part (shape + material overrides)
inline constexpr uint32_t MeshOverlay = 0x0C1FE246;     // XMOL: glasses, beards and other meshes worn over the face
inline constexpr uint32_t TextureOverlay = 0x2C1FD8A1;  // TXOL: eyebrows, makeup, stubble painted onto the face
inline constexpr uint32_t ObjectDefinition = 0x4F424A44; // OBJD: a Sim's object, with its GUID
} // namespace type_ids

// Row-major 3x4 affine transform (rotation in the first three columns,
// translation in the last), in the game's Z-up space.
struct SimTransform {
    float m[3][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}};

    static SimTransform from(const sg::Transform& t);
    static SimTransform rotation(const float axis[3], float radians, const float about[3]);
    SimTransform operator*(const SimTransform& b) const; // apply b, then this
    SimTransform inverse() const;
    void point(const float* in, float* out) const;
    void vector(const float* in, float* out) const;
    const float* translation_column(float out[3]) const;
};

// A skeleton from a CRES: its transform nodes in tree order.
struct SimSkeleton {
    struct Bone {
        std::string name;
        int parent = -1;
        int32_t bone_id = -1; // the joint index skinned vertices refer to
        sg::Transform local;  // rest pose, relative to the parent
        float orientation[4] = {0, 0, 0, 1}; // joint orientation (quaternion)
        SimTransform world;   // rest pose
    };
    std::vector<Bone> bones;
    // A teen's: its size against the shared skeleton, which the adults'
    // animations (that teens play too) place their targets for.
    float scale = 1;

    int find(std::string_view name) const;
    static SimSkeleton from(const sg::Collection& cres);
};

// What a Sim's model needs to be animated: its skeleton and each mesh's
// bind-pose vertices with their bone weights. `meshes` lines up with the
// model's meshes; a mesh without skinning has empty vectors.
struct SimRig {
    struct Mesh {
        std::vector<float> positions; // xyz per vertex
        std::vector<float> normals;   // xyz per vertex
        std::vector<int16_t> bones;   // four skeleton bone ids per vertex, -1 unused
        std::vector<float> weights;   // four per vertex
        // By bone id: from the geometry's space into the joint's space as bound.
        std::vector<SimTransform> inverse_bind;
        // Its blend shapes (a face's: "x_mouth", "l_cheekpuff"): what each
        // adds to the positions.
        struct Shape {
            std::string name;
            std::vector<float> deltas; // xyz per vertex
        };
        std::vector<Shape> shapes;
    };
    SimSkeleton skeleton;
    std::vector<Mesh> meshes;
    char age = 'a'; // first letter of the outfit's names: b, p (toddler), c, t, a, e
    char gender = 'm'; // second letter of the outfit's names: m or f

    // The breathing idle this Sim's age plays, empty for none.
    std::string idle_animation() const;
    // The everyday walk for this Sim's age and gender, empty when it can't walk.
    std::string walk_animation() const;
    std::string swim_animation() const; // empty for those too young to swim
};

// The skeleton's bones in world space at `tick` of `animation`. Bones the
// animation does not key keep their rest pose; legs (and arms the animation
// leaves to hand targets) are bent by two-bone IK to reach the targets the
// animation keys.
// `which` picks whose channels move it: an object's skeleton shares node
// names ("root_rot") with the Sim's in the same a2o animation.
// Where a node of the animation's IK object (the espresso machine's
// steamer lever, by its name's hash) is in the animation's space, for hand
// targets keyed from it; none when the object or node isn't known.
// (With the node a mirrored animation uses instead, 0 for none: the
// chair's seat grab on the Sim's other side.)
using IkObjectFrame = std::function<std::optional<SimTransform>(uint32_t node_hash, uint32_t mirror_hash)>;
// What a limb's IK was asked for and what it reached, in the animation's
// space (for the animation lab's overlay): the end bone, its goal, the
// pole its middle joint bent toward (when keyed) and where the end got to.
struct IkTrace {
    std::string end;
    std::array<float, 3> goal{}, pole{}, reached{};
    bool has_pole = false;
};
std::vector<SimTransform> pose_skeleton(const SimSkeleton& skeleton, const Animation& animation, float tick,
    Animation::Skeletons which = Animation::Skeletons::Any, const IkObjectFrame* ik_object = nullptr, std::vector<IkTrace>* ik_trace = nullptr);

// The posed bones (from pose_skeleton) by skeleton bone id, the ids skinned
// vertices refer to.
std::vector<SimTransform> joint_transforms(const SimSkeleton& skeleton, const std::vector<SimTransform>& world);

// Skins one rig mesh to `joints` (from joint_transforms), writing the
// positions and normals of the model mesh's vertices (uvs stay). With
// `shapes` (one weight per SimRig::Mesh::shapes) its blend shapes are added first.
void skin_sim_mesh(const SimRig::Mesh& rig, const std::vector<SimTransform>& joints, ModelMesh& mesh, const std::vector<float>& shapes = {});

// The weight `animation` gives each of a rig mesh's blend shapes at `tick`:
// a face chewing, talking, smiling. 0 for those it doesn't key.
std::vector<float> shape_weights(const SimRig::Mesh& rig, const Animation& animation, float tick);

// How far each joint of an object's skeleton has moved from its rest pose
// at `tick` of `animation`, by bone id: what pose_object_mesh applies.
// Where an animation has the Sim's root at `tick`, on the floor: position in
// the animation's space and heading (radians, 0 = facing +Y, turning as
// rotation about +Z does). `found` is false without a root bone.
struct RootPlacement {
    float x = 0, y = 0, yaw = 0;
    bool found = false;
};
RootPlacement root_placement(const SimSkeleton& skeleton, const Animation& animation, float tick);

// The game plays some animations mirrored, left for right (getting into a
// chair from its left side with the animation made for its right): the
// skeleton's own counterpart of a bone ("l_hand" for "r_hand"; the bone
// itself in the middle), the posed bones (from pose_skeleton) mirrored
// across the Sim's own left-right axis (X: the skeleton is symmetric about
// it), and where such an animation has the Sim's root.
std::string mirrored_bone(std::string_view name);
void mirror_pose(const SimSkeleton& skeleton, std::vector<SimTransform>& world);
// The same for an object's joints, about the object's own middle, as
// `animation` has them.
void mirror_object_pose(const SimSkeleton& skeleton, const Animation& animation, std::vector<SimTransform>& world);
inline RootPlacement mirrored(RootPlacement r)
{
    r.x = -r.x;
    r.yaw = -r.yaw;
    return r;
}

// An upper-body animation (eating) laid over a pose whose root leans (a
// seated Sim's, tipped back): the animation keys the spine from an upright
// root, so the root is stood up, facing as it was, and what hangs from it
// that the animation leaves to the pose (the hips) is turned back to where
// it was. `layered` is `top` over the pose (Animation::over).
void stand_root_up(const SimSkeleton& skeleton, const Animation& top, Animation& layered);

// Whether such an animation is made for a seated Sim, to be left on its
// tipped-back root: on an upright one it bends the Sim well forward. Talk at a
// table, clapping in a chair and reading a magazine all do.
bool keyed_for_a_seat(const SimSkeleton& skeleton, const Animation& top);

std::vector<SimTransform> object_joint_deltas(const SimSkeleton& skeleton, const Animation& animation, float tick, bool mirrored = false);

// Moves an object mesh's parts: each vertex of `rest` (as the model library
// built it, in the rest pose) follows its joint (ModelMesh::joints) by
// `deltas`, written to `out`'s positions and normals. Meshes without joints
// are copied unchanged. With `weights` (one per ModelMesh::morphs), each
// morph's offsets are added first, by its weight.
void pose_object_mesh(const ModelMesh& rest, const std::vector<SimTransform>& deltas, ModelMesh& out);
void pose_object_mesh(const ModelMesh& rest, const std::vector<SimTransform>& deltas, ModelMesh& out, const std::vector<float>& weights);

// The weight `animation` gives each of a mesh's morphs at `tick` (a channel
// of the morph's name keying Weight). Those it doesn't key stay as `held`
// (the weights before it) has them, 0 without.
std::vector<float> object_morph_weights(const ModelMesh& mesh, const Animation& animation, float tick, const std::vector<float>& held = {});

// A neighborhood's Sims by object GUID: the GUID in each character file's
// object definition, mapped to that file.
std::unordered_map<uint32_t, std::filesystem::path> character_files_by_guid(const std::filesystem::path& characters_folder);

// The character file of a person on a lot, found by the Sim GUID its object
// record holds. Empty for a Sim with no character file here (a visitor from
// another neighborhood). File names in the record are not used: a record also
// names the Sims it knows.
std::filesystem::path person_character_file(std::span<const uint8_t> record,
    const std::unordered_map<uint32_t, std::filesystem::path>& by_guid);

// A Sim's look as Create a Sim puts it together from the game's parts: each
// part a skin entry (GZPS, or a SHPE/CRES key) by its outfit slot.
struct SimLook {
    char age = 'a';    // b, p (toddler), c, t, a or e
    char gender = 'f'; // f or m
    int skin_tone = 2; // the game's tones, 1 (lightest) to 4 (darkest); 5 is the alien green
    struct Part {
        std::string category; // hair, face, top, body, bottom, accessory
        ResourceKey key;
    };
    std::vector<Part> parts;
};

// The game's age bit for an age letter (1 toddler, 2 child, 4 teen, 8 adult,
// 16 elder, 32 baby), and back.
uint32_t age_flag(char age);
char age_letter(uint32_t flag);

// Builds a neighborhood Sim's everyday look as one static model: the parts
// their appearance lists (body, head, hair...), each with its texture layered
// the way the game composites it (skin under clothes, face layers), posed
// from the arms-out bind pose to arms at the sides.
// The outfits a Sim's package has clothes for, by the same flags as
// SimBuilder::build's.
uint32_t character_outfits(const std::filesystem::path& character_file);

class SimBuilder {
public:
    struct Stats {
        int parts = 0;
        int missing_parts = 0;
        int missing_textures = 0;
        bool skeleton = false;
    };

    // Decoded textures of the game's own parts, kept between builds.
    struct TextureCache {
        struct Image {
            std::vector<uint8_t> rgba;
            int width = 0, height = 0;
        };
        std::unordered_map<std::string, std::shared_ptr<const Image>> images; // by lowercase name
        size_t bytes = 0;
    };

    SimBuilder(const ResourceIndex& resources, ModelLibrary& library) : m_resources(resources), m_library(library) {}

    // `character_file` is the Sim's package in the neighborhood's Characters folder.
    // `rig`, when given, receives what it takes to animate the model.
    // `outfit`: which of the Sim's outfits, by the flag its appearance lists
    // it under (1 everyday, 8 swimwear, 16 sleepwear, 32 formal, 64
    // underwear, 128 naked, 256 maternity, 512 athletic). Naked keeps the
    // everyday hair (the naked list has a bald placeholder).
    // `uniform`: the group of an outfit object (a job's or service Sim's
    // clothes); its parts for the Sim's age and gender go over the Sim's own.
    std::shared_ptr<const Model> build(const std::filesystem::path& character_file, std::string& error, Stats* stats = nullptr,
        SimRig* rig = nullptr, uint32_t outfit = 1, uint32_t uniform = 0);
    // A Sim put together in Create a Sim, from the game's parts alone.
    std::shared_ptr<const Model> build(const SimLook& look, std::string& error, Stats* stats = nullptr, SimRig* rig = nullptr);

private:
    const ResourceIndex& m_resources;
    ModelLibrary& m_library;
    // type -> (group << 32 | instance) -> full key; filled on first use.
    std::unordered_map<uint32_t, std::unordered_map<uint64_t, ResourceKey>> m_low_keys;
    TextureCache m_textures;
};

} // namespace genie

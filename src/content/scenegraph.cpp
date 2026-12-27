#include "content/scenegraph.h"

#include "content/binary_reader.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <format>

namespace genie::sg {
namespace {

constexpr uint32_t kRcolMark = 0xFFFF0001;

// Geometry element ids inside a GMDC.
constexpr uint32_t kElemPosition = 0x5B830781;
constexpr uint32_t kElemNormal = 0x3B83078B;
constexpr uint32_t kElemUv = 0xBB8307AB;
constexpr uint32_t kElemColor = 0xDB830795; // one ARGB word per vertex (ground shadows' fading)
constexpr uint32_t kElemBlendIndices = 0xFBD70111; // four bone bytes per vertex (0xFF unused)
constexpr uint32_t kElemBlendWeights = 0x3BD70105; // one to three floats per vertex
constexpr uint32_t kElemMorphDeltas = 0x5CF2CFE1;  // xyz offsets per vertex, one element per morph slot
constexpr uint32_t kElemMorphMap = 0xDCF2CFDC;     // four bytes per vertex: the morph target in each slot (0 none)

struct TypeInfo {
    std::string name;
    uint32_t id = 0;
    uint32_t version = 0;
};

TypeInfo type_info(BinaryReader& r)
{
    TypeInfo t;
    t.name = r.var_string();
    t.id = r.u32();
    t.version = r.u32();
    return t;
}

Ref ref(BinaryReader& r)
{
    Ref out;
    if (r.u8() == 0) return out;
    const bool internal = r.u8() == 0;
    out.index = r.i32();
    out.kind = internal ? Ref::Kind::Internal : Ref::Kind::External;
    return out;
}

void refs(BinaryReader& r, std::vector<Ref>& out)
{
    const uint32_t n = r.u32();
    if (n > r.remaining()) {
        r.skip(r.remaining() + 1);
        return;
    }
    for (uint32_t i = 0; i < n && r.ok(); ++i) out.push_back(ref(r));
}

// cSGResource: type info + name.
std::string sg_resource(BinaryReader& r)
{
    type_info(r);
    return r.var_string();
}

// cObjectGraphNode: extensions + tag.
std::string object_graph_node(BinaryReader& r, std::vector<Ref>* extensions_out = nullptr)
{
    const TypeInfo t = type_info(r);
    std::vector<Ref> extensions;
    refs(r, extensions);
    if (extensions_out) *extensions_out = std::move(extensions);
    return t.version >= 4 ? r.var_string() : std::string{};
}

// cCompositionTreeNode: graph node + child references.
void composition_tree(BinaryReader& r, Block& b)
{
    type_info(r);
    b.name = object_graph_node(r, &b.extensions);
    refs(r, b.children);
}

// Body of cTransformNode (after its type info).
void transform_body(BinaryReader& r, Block& b)
{
    composition_tree(r, b);
    for (float& v : b.transform.t) v = r.f32();
    for (float& v : b.transform.q) v = r.f32();
    b.bone_id = r.i32();
    b.has_transform = true;
}

// cRenderableNode -> cBoundedNode -> cTransformNode.
void renderable_node(BinaryReader& r, Block& b)
{
    type_info(r); // cRenderableNode
    type_info(r); // cBoundedNode
    type_info(r); // cTransformNode
    transform_body(r, b);
    r.u8(); // bounded: unused flag
    r.u8(); // part of all render groups
    const uint32_t groups = r.u32();
    for (uint32_t i = 0; i < groups && r.ok(); ++i) r.var_string();
    r.u32(); // render group id
    r.u8();  // add to display list
}

std::vector<uint32_t> indices(BinaryReader& r, uint32_t version)
{
    const uint32_t n = r.u32();
    const size_t each = version < 3 ? 4 : 2;
    if (static_cast<size_t>(n) * each > r.remaining()) {
        r.skip(r.remaining() + 1);
        return {};
    }
    std::vector<uint32_t> out(n);
    for (auto& v : out) v = version < 3 ? r.u32() : r.u16();
    return out;
}

// Reads one data list item. With `b`, the top list's name goes to b.name and
// the strings directly in it to b.properties (name, value): an effects list
// ("EffectsList": slot name -> effect name).
void data_list_item(BinaryReader& r, int depth, Block* b = nullptr)
{
    const uint8_t type = r.u8();
    std::string name = r.var_string();
    switch (type) {
    case 1: r.u8(); break;
    case 2:
    case 3: r.u32(); break;
    case 4: r.skip(8); break;
    case 5: r.skip(12); break;
    case 6: {
        std::string value = r.var_string();
        if (b && depth == 1) b->properties.emplace_back(std::move(name), std::move(value));
        break;
    }
    case 7: {
        const uint32_t n = r.u32();
        if (depth > 16 || n > r.remaining()) {
            r.skip(r.remaining() + 1);
            return;
        }
        if (b && depth == 0) b->name = name;
        for (uint32_t i = 0; i < n && r.ok(); ++i) data_list_item(r, depth + 1, depth == 0 ? b : nullptr);
        break;
    }
    case 8: r.skip(16); break;
    case 9: r.skip(r.u32()); break;
    default: r.skip(r.remaining() + 1); break; // unknown type: fail
    }
}

bool read_shape(BinaryReader& r, Block& b)
{
    b.name = sg_resource(r);
    type_info(r); // cReferentNode
    object_graph_node(r);
    if (b.version > 6) {
        const uint32_t lods = r.u32();
        if (lods > r.remaining()) return false;
        r.skip(static_cast<size_t>(lods) * 4);
    }
    const uint32_t meshes = r.u32();
    for (uint32_t i = 0; i < meshes && r.ok(); ++i) {
        const uint32_t lod = r.u32();
        bool by_reference = true;
        if (b.version >= 8) by_reference = r.u8() == 0;
        if (by_reference) {
            // A link to the geometry node in the shape's file links (the
            // faces in Sims' character files are linked this way).
            b.mesh_links.emplace_back(lod, ref(r));
            continue;
        }
        b.meshes.emplace_back(lod, r.var_string());
    }
    const uint32_t binds = r.u32();
    for (uint32_t i = 0; i < binds && r.ok(); ++i) {
        std::string group = r.var_string();
        std::string material = r.var_string();
        b.bindings.emplace_back(std::move(group), std::move(material));
        r.u8(); // add to default render group
        const uint32_t extra = r.u32();
        for (uint32_t j = 0; j < extra && r.ok(); ++j) r.var_string();
        r.u32(); // render group id
    }
    return r.ok();
}

bool read_geometry_node(BinaryReader& r, Block& b)
{
    object_graph_node(r);
    b.name = sg_resource(r);
    if (b.version > 6) r.u8();
    if (b.version == 11) r.skip(2);
    if (b.version == 6) r.skip(3);
    if (b.version < 8) return r.ok();
    if (b.version < 10) r.skip(12);
    b.geometry = ref(r);
    return r.ok();
}

bool read_material(BinaryReader& r, Block& b)
{
    b.name = sg_resource(r);
    r.var_string(); // material name
    b.material_type = r.var_string();
    const uint32_t props = r.u32();
    for (uint32_t i = 0; i < props && r.ok(); ++i) {
        std::string k = r.var_string();
        std::string v = r.var_string();
        b.properties.emplace_back(std::move(k), std::move(v));
    }
    const uint32_t textures = r.u32();
    for (uint32_t i = 0; i < textures && r.ok(); ++i) b.textures.push_back(r.var_string());
    return r.ok();
}

void skip_bounds_geometry(BinaryReader& r, uint32_t version)
{
    const uint32_t verts = r.u32();
    if (verts == 0) return;
    const uint32_t faces = r.u32();
    r.skip(static_cast<size_t>(verts) * 12);
    r.skip(static_cast<size_t>(faces) * (version < 4 ? 4 : 2));
}

bool read_geometry_data(BinaryReader& r, Block& b, std::string& error)
{
    b.name = sg_resource(r);
    const uint32_t v = b.version;

    struct Element {
        uint32_t id = 0;
        std::vector<float> data;
        std::vector<uint8_t> bytes; // blend indices
        uint32_t repeat = 0;
    };
    std::vector<Element> elements;
    const uint32_t element_count = r.u32();
    for (uint32_t i = 0; i < element_count && r.ok(); ++i) {
        Element e;
        r.u32();
        e.id = r.u32();
        e.repeat = r.u32(); // which of several elements of one kind (a morph's slot)
        const uint32_t format = r.u32(); // 4 = one 32-bit word per value
        r.u32();
        const uint32_t size = r.u32();
        if (size > r.remaining()) {
            error = "GMDC element data truncated";
            return false;
        }
        if (e.id == kElemBlendIndices || e.id == kElemMorphMap || (e.id == kElemColor && format == 4)) {
            e.bytes.resize(size);
            for (auto& v : e.bytes) v = r.u8();
        } else if (e.id == kElemPosition || e.id == kElemNormal || e.id == kElemUv || e.id == kElemBlendWeights || e.id == kElemMorphDeltas) {
            e.data.resize(size / 4);
            for (auto& f : e.data) f = r.f32();
            r.skip(size % 4);
        } else {
            r.skip(size);
        }
        indices(r, v);
        elements.push_back(std::move(e));
    }

    struct Component {
        std::vector<uint32_t> elements, vertex_alias, normal_alias, uv_alias;
    };
    std::vector<Component> components;
    const uint32_t component_count = r.u32();
    for (uint32_t i = 0; i < component_count && r.ok(); ++i) {
        Component c;
        c.elements = indices(r, v);
        r.u32(); // vertex count
        r.u32(); // element index count
        c.vertex_alias = indices(r, v);
        c.normal_alias = indices(r, v);
        c.uv_alias = indices(r, v);
        components.push_back(std::move(c));
    }

    const uint32_t primitive_count = r.u32();
    for (uint32_t i = 0; i < primitive_count && r.ok(); ++i) {
        r.u32(); // primitive type
        const uint32_t component = r.u32();
        Primitive p;
        p.name = r.var_string();
        p.indices = indices(r, v);
        r.i32();
        const std::vector<uint32_t> remap = v > 1 ? indices(r, v) : std::vector<uint32_t>{}; // part bone -> joint
        if (!r.ok()) break;
        if (component >= components.size()) {
            error = "GMDC primitive references a missing component";
            return false;
        }
        const Component& c = components[component];

        // Gathers one attribute through the component's alias table.
        auto gather = [&](uint32_t id, int width, const std::vector<uint32_t>& alias, std::vector<float>& out) {
            for (uint32_t ei : c.elements) {
                if (ei >= elements.size() || elements[ei].id != id) continue;
                const auto& src = elements[ei].data;
                const size_t count = src.size() / width;
                if (alias.empty()) {
                    out.assign(src.begin(), src.begin() + count * width);
                } else {
                    out.reserve(alias.size() * width);
                    for (uint32_t a : alias) {
                        for (int k = 0; k < width; ++k) out.push_back(a < count ? src[a * width + k] : 0.0f);
                    }
                }
                return;
            }
        };
        gather(kElemPosition, 3, c.vertex_alias, p.positions);
        gather(kElemNormal, 3, c.normal_alias, p.normals);
        gather(kElemUv, 2, c.uv_alias, p.uvs);
        // Vertex colours follow the positions; only their alpha is used.
        for (uint32_t ei : c.elements) {
            if (ei >= elements.size() || elements[ei].id != kElemColor) continue;
            const auto& src = elements[ei].bytes;
            const size_t count = src.size() / 4;
            auto alpha = [&](size_t a) { return a < count ? src[a * 4 + 3] / 255.0f : 0.0f; };
            if (c.vertex_alias.empty()) {
                for (size_t a = 0; a < count; ++a) p.alphas.push_back(alpha(a));
            } else {
                for (uint32_t a : c.vertex_alias) p.alphas.push_back(alpha(a));
            }
            break;
        }

        const size_t vcount = p.positions.size() / 3;
        // Skin: bone bytes through the part's remap, weights (the last one
        // is what the stored ones leave). Both follow the position aliases.
        const Element* bi = nullptr;
        const Element* bw = nullptr;
        size_t raw_positions = 0;
        for (uint32_t ei : c.elements) {
            if (ei >= elements.size()) continue;
            if (elements[ei].id == kElemBlendIndices) bi = &elements[ei];
            if (elements[ei].id == kElemBlendWeights) bw = &elements[ei];
            if (elements[ei].id == kElemPosition) raw_positions = elements[ei].data.size() / 3;
        }
        if (bi && bw && raw_positions > 0 && bi->bytes.size() >= raw_positions * 4) {
            const size_t per = std::clamp<size_t>((bw->data.size() + raw_positions / 2) / raw_positions, 1, 3);
            p.bones.resize(vcount * 4, -1);
            p.weights.resize(vcount * 4, 0.0f);
            for (size_t i = 0; i < vcount; ++i) {
                const size_t src = c.vertex_alias.empty() ? i : (i < c.vertex_alias.size() ? c.vertex_alias[i] : raw_positions);
                if (src >= raw_positions) continue;
                float left = 1.0f;
                for (size_t k = 0; k < 4; ++k) {
                    const uint8_t b = bi->bytes[src * 4 + k];
                    float w = 0.0f;
                    if (k < per) {
                        const size_t wi = src * per + k;
                        w = wi < bw->data.size() ? bw->data[wi] : 0.0f;
                        left -= w;
                    } else if (k == per) {
                        w = std::max(0.0f, left);
                    }
                    if (b == 0xFF) continue;
                    p.bones[i * 4 + k] = static_cast<int16_t>(b < remap.size() ? remap[b] : b);
                    p.weights[i * 4 + k] = w;
                }
            }
        }
        if (p.bones.empty() && remap.size() == 1 && remap[0] < 1024) p.rigid_joint = static_cast<int16_t>(remap[0]);
        // Morphs: each vertex names, per slot (byte), the target whose
        // offsets that slot's delta element holds for it. Both follow the
        // position aliases.
        const Element* morph_map = nullptr;
        std::vector<const Element*> slots(4, nullptr);
        for (uint32_t ei : c.elements) {
            if (ei >= elements.size()) continue;
            const Element& el = elements[ei];
            if (el.id == kElemMorphMap && !el.bytes.empty()) morph_map = &el;
            if (el.id == kElemMorphDeltas && el.repeat < slots.size() && !el.data.empty()) slots[el.repeat] = &el;
        }
        if (morph_map && raw_positions > 0 && morph_map->bytes.size() >= raw_positions * 4) {
            for (size_t i = 0; i < vcount; ++i) {
                const size_t src = c.vertex_alias.empty() ? i : (i < c.vertex_alias.size() ? c.vertex_alias[i] : raw_positions);
                if (src >= raw_positions) continue;
                for (size_t k = 0; k < slots.size(); ++k) {
                    const uint8_t target = morph_map->bytes[src * 4 + k];
                    if (!target || !slots[k] || slots[k]->data.size() < (src + 1) * 3) continue;
                    auto m = std::find_if(p.morphs.begin(), p.morphs.end(), [&](const Primitive::Morph& x) { return x.target == target; });
                    if (m == p.morphs.end()) {
                        p.morphs.push_back({target, std::vector<float>(vcount * 3, 0.0f)});
                        m = p.morphs.end() - 1;
                    }
                    for (int a = 0; a < 3; ++a) m->deltas[i * 3 + a] = slots[k]->data[src * 3 + a];
                }
            }
        }
        if (p.normals.size() != vcount * 3) p.normals.clear();
        if (p.uvs.size() != vcount * 2) p.uvs.clear();
        if (p.alphas.size() != vcount) p.alphas.clear();
        bool valid = vcount > 0 && p.indices.size() % 3 == 0;
        for (uint32_t idx : p.indices) valid = valid && idx < vcount;
        if (valid) b.primitives.push_back(std::move(p));
    }

    // Bind poses, morph targets, static bounds, bone bounds.
    const uint32_t poses = r.u32();
    if (static_cast<size_t>(poses) * 28 > r.remaining()) {
        error = "GMDC bind poses are truncated";
        return false;
    }
    b.bind_poses.resize(poses);
    for (Transform& t : b.bind_poses) {
        for (float& q : t.q) q = r.f32();
        for (float& x : t.t) x = r.f32();
    }
    const uint32_t morphs = r.u32();
    for (uint32_t i = 0; i < morphs && r.ok(); ++i) {
        std::string group = r.var_string();
        std::string name = r.var_string();
        b.morph_names.emplace_back(std::move(group), std::move(name));
    }
    skip_bounds_geometry(r, v);
    const uint32_t bones = r.u32();
    for (uint32_t i = 0; i < bones && r.ok(); ++i) skip_bounds_geometry(r, v);
    if (!r.ok()) {
        error = "GMDC truncated";
        return false;
    }
    return true;
}

// Moves `r` to the start of the next block, whose header is its type name
// (a short "c..." string) and then `type`; to the end when `type` is 0 (no
// block follows). For blocks whose tail isn't read.
bool skip_to_block(BinaryReader& r, std::span<const uint8_t> data, uint32_t type)
{
    if (type == 0) {
        r.seek(data.size());
        return true;
    }
    for (size_t at = r.pos(); at + 1 < data.size(); ++at) {
        const size_t length = data[at];
        if (length < 2 || length > 64 || at + 1 + length + 4 > data.size() || data[at + 1] != 'c') continue;
        uint32_t id = 0;
        std::memcpy(&id, &data[at + 1 + length], 4);
        if (id != type) continue;
        if (!std::all_of(&data[at + 1], &data[at + 1 + length], [](uint8_t ch) { return std::isalnum(ch) != 0; })) continue;
        r.seek(at);
        return true;
    }
    return false;
}

// Reads one block body. Returns false if the block type is unsupported or malformed.
bool read_block(BinaryReader& r, Block& b, std::string& error)
{
    switch (b.type) {
    case block::ResourceNode: {
        if (r.u8() != 0) {
            const std::string resource = sg_resource(r);
            composition_tree(r, b);
            b.name = resource;
        } else {
            b.name = object_graph_node(r);
        }
        b.location = ref(r);
        r.u32(); // skin type
        return r.ok();
    }
    case block::TransformNode:
        transform_body(r, b);
        return r.ok();
    case block::ShapeRefNode: {
        renderable_node(r, b);
        refs(r, b.shapes);
        r.u32(); // display list flags
        const uint32_t weights = r.u32();
        if (weights > r.remaining()) return false;
        r.skip(static_cast<size_t>(weights) * 4);
        if (b.version >= 21) {
            for (uint32_t i = 0; i < weights && r.ok(); ++i) r.var_string();
        }
        r.skip(r.u32()); // material float block
        if (b.version > 19) r.u32(); // shape color
        return r.ok();
    }
    case block::LightRefNode: {
        renderable_node(r, b);
        if (b.version < 10) {
            if (r.u32() == 1) b.location = ref(r);
            const uint8_t count = r.u8();
            const bool has_second = r.u8() != 0;
            if (count == 1 && has_second) ref(r);
        } else {
            b.location = ref(r); // the light: a point, a spot, a room's
            const uint8_t count = r.u8();
            const bool missing = r.u8() != 0;
            if (count == 1 && !missing) ref(r);
        }
        return r.ok();
    }
    case block::ViewerRefNodeRecursive:
        // A mirror's reflection camera: a node in the tree (its children can
        // be the mirror's shapes). The viewer settings after it aren't read;
        // Collection::parse skips to the next block.
        type_info(r); // cViewerRefNodeBase
        renderable_node(r, b);
        return r.ok();
    case block::DataListExtension:
        type_info(r); // cExtension
        data_list_item(r, 0, &b);
        return r.ok();
    case block::TagExtension: {
        type_info(r); // cExtension
        r.skip(r.u8());
        return r.ok();
    }
    case block::BoneDataExtension:
        type_info(r); // cExtension
        r.skip(16);   // heading, mirror and stretch axes, stretch factor
        if (b.version > 3) {
            for (float& q : b.joint_orientation) q = r.f32();
        }
        return r.ok();
    case block::Shape: return read_shape(r, b);
    case block::GeometryNode: return read_geometry_node(r, b);
    case block::Material: return read_material(r, b);
    case block::GeometryData: return read_geometry_data(r, b, error);
    default:
        error = std::format("unsupported scenegraph block {} (0x{:08X})", b.type_name, b.type);
        return false;
    }
}

} // namespace

const std::string* Block::property(std::string_view key) const
{
    for (const auto& [k, v] : properties) {
        if (k == key) return &v;
    }
    return nullptr;
}

const Block* Collection::first(uint32_t block_type) const
{
    for (const auto& b : blocks) {
        if (b.type == block_type) return &b;
    }
    return nullptr;
}

std::optional<ResourceKey> Collection::link(const Ref& ref, uint32_t own_group) const
{
    if (ref.kind != Ref::Kind::External || ref.index < 0 || static_cast<size_t>(ref.index) >= links.size()) return std::nullopt;
    ResourceKey k = links[static_cast<size_t>(ref.index)];
    if (k.group == kLocalGroup) k.group = own_group;
    return k;
}

std::optional<Collection> Collection::parse(std::span<const uint8_t> data, std::string& error)
{
    BinaryReader r(data);
    Collection c;
    uint32_t first = r.u32();
    bool long_links = false;
    if (first == kRcolMark) {
        long_links = true;
        first = r.u32();
    }
    const uint32_t link_count = first;
    if (static_cast<size_t>(link_count) * 12 > r.remaining()) {
        error = "scenegraph link table is invalid";
        return std::nullopt;
    }
    for (uint32_t i = 0; i < link_count; ++i) {
        ResourceKey k;
        k.group = r.u32();
        k.instance = r.u32();
        if (long_links) k.instance_high = r.u32();
        k.type = r.u32();
        c.links.push_back(k);
    }
    const uint32_t block_count = r.u32();
    if (!r.ok() || static_cast<size_t>(block_count) * 4 > r.remaining()) {
        error = "scenegraph block table is invalid";
        return std::nullopt;
    }
    std::vector<uint32_t> types(block_count);
    for (auto& t : types) t = r.u32();

    for (uint32_t i = 0; i < block_count; ++i) {
        Block b;
        const TypeInfo t = type_info(r);
        b.type = types[i];
        b.type_name = t.name;
        b.version = t.version;
        if (!r.ok() || t.id != types[i]) {
            error = std::format("scenegraph block {} header does not match its type", i);
            c.complete = false;
            break;
        }
        std::string block_error;
        if (!read_block(r, b, block_error) || !r.ok()) {
            error = block_error.empty() ? std::format("scenegraph block {} ({}) is truncated", i, t.name) : block_error;
            c.complete = false;
            break;
        }
        if (b.type == block::ViewerRefNodeRecursive && !skip_to_block(r, data, i + 1 < block_count ? types[i + 1] : 0)) {
            error = std::format("scenegraph block {} ({}): next block not found", i, t.name);
            c.blocks.push_back(std::move(b));
            c.complete = false;
            break;
        }
        c.blocks.push_back(std::move(b));
    }
    if (c.blocks.empty()) {
        if (error.empty()) error = "scenegraph resource has no blocks";
        return std::nullopt;
    }
    return c;
}

std::string strip_name_prefix(const std::string& name)
{
    const auto bang = name.rfind('!');
    return bang == std::string::npos ? name : name.substr(bang + 1);
}

} // namespace genie::sg

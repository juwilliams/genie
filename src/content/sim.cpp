#include "content/sim.h"

#include "content/dbpf.h"
#include "content/hash.h"
#include "content/property_set.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <format>
#include <functional>
#include <map>
#include <numbers>
#include <unordered_map>
#include <unordered_set>

namespace genie {

// ---------------------------------------------------------------- transforms

SimTransform SimTransform::from(const sg::Transform& t)
{
    SimTransform a;
    const float x = t.q[0], y = t.q[1], z = t.q[2], w = t.q[3];
    const float n = std::sqrt(x * x + y * y + z * z + w * w);
    if (n > 1e-6f) {
        const float qx = x / n, qy = y / n, qz = z / n, qw = w / n;
        a.m[0][0] = 1 - 2 * (qy * qy + qz * qz);
        a.m[0][1] = 2 * (qx * qy - qz * qw);
        a.m[0][2] = 2 * (qx * qz + qy * qw);
        a.m[1][0] = 2 * (qx * qy + qz * qw);
        a.m[1][1] = 1 - 2 * (qx * qx + qz * qz);
        a.m[1][2] = 2 * (qy * qz - qx * qw);
        a.m[2][0] = 2 * (qx * qz - qy * qw);
        a.m[2][1] = 2 * (qy * qz + qx * qw);
        a.m[2][2] = 1 - 2 * (qx * qx + qy * qy);
    }
    for (int r = 0; r < 3; ++r) a.m[r][3] = t.t[r];
    return a;
}

SimTransform SimTransform::rotation(const float axis[3], float radians, const float about[3])
{
    const float l = std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
    SimTransform r;
    if (l < 1e-8f) return r;
    const float x = axis[0] / l, y = axis[1] / l, z = axis[2] / l;
    const float c = std::cos(radians), s = std::sin(radians), t = 1 - c;
    r.m[0][0] = t * x * x + c;     r.m[0][1] = t * x * y - s * z; r.m[0][2] = t * x * z + s * y;
    r.m[1][0] = t * x * y + s * z; r.m[1][1] = t * y * y + c;     r.m[1][2] = t * y * z - s * x;
    r.m[2][0] = t * x * z - s * y; r.m[2][1] = t * y * z + s * x; r.m[2][2] = t * z * z + c;
    // Turning about a point: p' = R (p - a) + a.
    for (int i = 0; i < 3; ++i) {
        r.m[i][3] = about[i] - (r.m[i][0] * about[0] + r.m[i][1] * about[1] + r.m[i][2] * about[2]);
    }
    return r;
}

SimTransform SimTransform::operator*(const SimTransform& b) const
{
    SimTransform o;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 4; ++c) {
            float s = c == 3 ? m[r][3] : 0.0f;
            for (int k = 0; k < 3; ++k) s += m[r][k] * b.m[k][c];
            o.m[r][c] = s;
        }
    }
    return o;
}

void SimTransform::point(const float* in, float* out) const
{
    for (int r = 0; r < 3; ++r) out[r] = m[r][0] * in[0] + m[r][1] * in[1] + m[r][2] * in[2] + m[r][3];
}

void SimTransform::vector(const float* in, float* out) const
{
    for (int r = 0; r < 3; ++r) out[r] = m[r][0] * in[0] + m[r][1] * in[1] + m[r][2] * in[2];
}

const float* SimTransform::translation_column(float out[3]) const
{
    for (int r = 0; r < 3; ++r) out[r] = m[r][3];
    return out;
}

SimTransform SimTransform::inverse() const
{
    const auto& a = m;
    const float det = a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
                      a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
    SimTransform o;
    if (std::fabs(det) < 1e-12f) return o;
    const float k = 1 / det;
    o.m[0][0] = (a[1][1] * a[2][2] - a[1][2] * a[2][1]) * k;
    o.m[0][1] = (a[0][2] * a[2][1] - a[0][1] * a[2][2]) * k;
    o.m[0][2] = (a[0][1] * a[1][2] - a[0][2] * a[1][1]) * k;
    o.m[1][0] = (a[1][2] * a[2][0] - a[1][0] * a[2][2]) * k;
    o.m[1][1] = (a[0][0] * a[2][2] - a[0][2] * a[2][0]) * k;
    o.m[1][2] = (a[0][2] * a[1][0] - a[0][0] * a[1][2]) * k;
    o.m[2][0] = (a[1][0] * a[2][1] - a[1][1] * a[2][0]) * k;
    o.m[2][1] = (a[0][1] * a[2][0] - a[0][0] * a[2][1]) * k;
    o.m[2][2] = (a[0][0] * a[1][1] - a[0][1] * a[1][0]) * k;
    for (int r = 0; r < 3; ++r) o.m[r][3] = -(o.m[r][0] * a[0][3] + o.m[r][1] * a[1][3] + o.m[r][2] * a[2][3]);
    return o;
}

namespace {

std::string lower(std::string s)
{
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool ends_with(const std::string& s, std::string_view suffix)
{
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool contains(const std::string& s, std::string_view part)
{
    return lower(s).find(part) != std::string::npos;
}

uint32_t parse_u32(const std::string* s)
{
    if (!s || s->empty()) return 0;
    return static_cast<uint32_t>(std::strtoul(s->c_str(), nullptr, s->starts_with("0x") || s->starts_with("0X") ? 16 : 10));
}

std::optional<int> parse_int(const std::string* s)
{
    if (!s || s->empty()) return std::nullopt;
    char* end = nullptr;
    const long v = std::strtol(s->c_str(), &end, 10);
    if (end == s->c_str()) return std::nullopt;
    return static_cast<int>(v);
}

// The group a "##0x1c0532fa!name" style name points into, if it says.
std::optional<uint32_t> name_group(const std::string& name)
{
    if (!name.starts_with('#')) return std::nullopt;
    const size_t start = name.find("0x");
    const size_t bang = name.find('!');
    if (start == std::string::npos || bang == std::string::npos || start > bang) return std::nullopt;
    return static_cast<uint32_t>(std::strtoul(name.substr(start + 2, bang - start - 2).c_str(), nullptr, 16));
}

constexpr float kArmDrop = 78.0f;   // degrees the upper arms come down from the bind pose
constexpr float kElbowBend = 8.0f;  // and the forearms bend forward

// Outfit slots, by bit in an outfit list's part mask.
constexpr std::pair<uint32_t, const char*> kCategories[] = {
    {0x01, "hair"}, {0x02, "face"}, {0x04, "top"}, {0x08, "body"}, {0x10, "bottom"}, {0x20, "accessory"},
};
constexpr uint32_t kEverydayOutfit = 1;
constexpr uint32_t kNakedOutfit = 128;

struct Part {
    std::string category;
    std::string name;
    sg::Primitive primitive; // positions/normals already through the shape's transform
    std::vector<sg::Transform> bind_poses; // its geometry's inverse bind pose per joint
    std::vector<std::string> shape_names;  // its blend shapes', by the number its morphs give
    const sg::Block* material = nullptr;
    std::shared_ptr<sg::Collection> material_owner;
};

// Everything one build needs: the character file and lookups through it.
class Build {
public:
    // Keys by (type, group, instance), for keys listed without their high
    // instance word (a skeleton is named by type, group and instance only).
    using LowKeys = std::unordered_map<uint32_t, std::unordered_map<uint64_t, ResourceKey>>;

    // `character` is the Sim's own package, if it has one (Create a Sim's
    // Sims are put together from the game's parts alone).
    Build(const ResourceIndex& resources, ModelLibrary& library, const DbpfPackage* character, LowKeys& low_keys)
        : m_resources(resources), m_library(library), m_character(character), m_low_keys(low_keys)
    {
    }

    std::optional<ResourceKey> full_key(const ResourceKey& key)
    {
        auto it = m_low_keys.find(key.type);
        if (it == m_low_keys.end()) {
            auto& map = m_low_keys[key.type];
            for (const ResourceKey& k : m_resources.keys_of_type(key.type)) map.emplace((static_cast<uint64_t>(k.group) << 32) | k.instance, k);
            it = m_low_keys.find(key.type);
        }
        const auto found = it->second.find((static_cast<uint64_t>(key.group) << 32) | key.instance);
        if (found == it->second.end()) return std::nullopt;
        return found->second;
    }

    // A resource: local-group keys from the character file, others from the
    // game (falling back to the scenegraph group for scenegraph types).
    std::optional<std::vector<uint8_t>> read(const ResourceKey& key)
    {
        std::string e;
        if ((key.group == sg::kLocalGroup || key.group == 0) && m_character) {
            for (const DbpfEntry& en : m_character->entries()) {
                if (en.key.type == key.type && en.key.instance == key.instance && (key.instance_high == 0 || en.key.instance_high == key.instance_high)) {
                    return m_character->read(en, e);
                }
            }
        }
        if (key.group == sg::kLocalGroup) return std::nullopt;
        if (auto d = m_resources.read(key, e)) return d;
        if (key.group != group_ids::Scenegraph) {
            ResourceKey k = key;
            k.group = group_ids::Scenegraph;
            if (auto d = m_resources.read(k, e)) return d;
        }
        if (key.instance_high == 0) {
            if (const auto full = full_key(key)) return m_resources.read(*full, e);
        }
        return std::nullopt;
    }

    std::optional<sg::Collection> collection(const ResourceKey& key)
    {
        auto d = read(key);
        if (!d) return std::nullopt;
        std::string e;
        return sg::Collection::parse(*d, e);
    }

    // A scenegraph resource by name: in the character file when `local`,
    // else in the group its name gives or the scenegraph group.
    std::optional<sg::Collection> named(const std::string& name, uint32_t type, bool local)
    {
        std::string bare = sg::strip_name_prefix(name);
        const std::string suffix = type == type_ids::ScenegraphTxmt ? "_txmt" : type == type_ids::ScenegraphGmnd ? "_gmnd" : "";
        if (!suffix.empty() && !ends_with(lower(bare), suffix)) bare += suffix;
        if (local) {
            ResourceKey key = key_from_name(bare, sg::kLocalGroup, type);
            if (auto c = collection(key)) return c;
            // A Sim's own resources in its character file (its face's
            // material) are keyed without the name's high instance.
            key.instance_high = 0;
            if (auto c = collection(key)) return c;
        }
        const uint32_t group = name_group(name).value_or(group_ids::Scenegraph);
        if (auto c = collection(key_from_name(bare, group, type))) return c;
        if (group != group_ids::Scenegraph) return collection(key_from_name(bare, group_ids::Scenegraph, type));
        return std::nullopt;
    }

    std::vector<ResourceKey> key_list(const ResourceKey& owner)
    {
        std::vector<ResourceKey> keys;
        auto d = read(ResourceKey{type_ids::ResourceKeyList, owner.group, owner.instance, owner.instance_high});
        if (!d) return keys;
        const auto& b = *d;
        auto u32 = [&](size_t at) -> uint32_t {
            uint32_t v = 0;
            if (at + 4 <= b.size()) std::memcpy(&v, b.data() + at, 4);
            return v;
        };
        size_t at = 0;
        uint32_t version = 1, count = u32(0);
        at = 4;
        if (count == 0xDEADBEEF) {
            version = u32(4);
            count = u32(8);
            at = 12;
        }
        const size_t each = version > 1 ? 16 : 12;
        for (uint32_t i = 0; i < count && at + each <= b.size(); ++i, at += each) {
            keys.push_back(ResourceKey{u32(at), u32(at + 4), u32(at + 8), version > 1 ? u32(at + 12) : 0});
        }
        return keys;
    }

    // A shape's parts at its best detail, through `xf`.
    void add_shape(const ResourceKey& shape_key, const SimTransform& xf, const std::string& category,
        const std::map<std::string, std::shared_ptr<sg::Collection>>& overrides, std::vector<Part>& out)
    {
        auto shape_c = collection(shape_key);
        const sg::Block* shape = shape_c ? shape_c->first(sg::block::Shape) : nullptr;
        if (!shape) {
            ++m_missing;
            return;
        }
        const bool local = shape_key.group == sg::kLocalGroup;
        // The geometry nodes at the best detail: named, or (a Sim's own face)
        // linked through the shape's file links.
        uint32_t best = UINT32_MAX;
        for (const auto& [lod, n] : shape->meshes) best = std::min(best, lod);
        for (const auto& [lod, link] : shape->mesh_links) best = std::min(best, lod);
        struct Node {
            std::optional<sg::Collection> gmnd;
            uint32_t group = 0; // where its geometry data is
        };
        std::vector<Node> nodes;
        for (const auto& [lod, mesh_name] : shape->meshes) {
            if (lod == best) nodes.push_back({named(mesh_name, type_ids::ScenegraphGmnd, local),
                local ? sg::kLocalGroup : name_group(mesh_name).value_or(group_ids::Scenegraph)});
        }
        for (const auto& [lod, link] : shape->mesh_links) {
            if (lod != best) continue;
            const auto key = shape_c->link(link, shape_key.group);
            if (key && key->type == type_ids::ScenegraphGmnd) nodes.push_back({collection(*key), key->group});
            else nodes.push_back({});
        }
        for (Node& n : nodes) {
            auto& gmnd = n.gmnd;
            const sg::Block* node = gmnd ? gmnd->first(sg::block::GeometryNode) : nullptr;
            const auto gmdc_key = node ? gmnd->link(node->geometry, n.group) : std::nullopt;
            auto gmdc = gmdc_key ? collection(*gmdc_key) : std::nullopt;
            const sg::Block* data = gmdc ? gmdc->first(sg::block::GeometryData) : nullptr;
            if (!data) {
                ++m_missing;
                continue;
            }
            for (const sg::Primitive& p : data->primitives) {
                if (contains(p.name, "shadow")) continue;
                Part part;
                part.category = category;
                part.name = p.name;
                part.primitive = p;
                part.bind_poses = data->bind_poses;
                for (const auto& [group, shape] : data->morph_names) part.shape_names.push_back(shape);
                const size_t n = p.positions.size() / 3;
                for (size_t i = 0; i < n; ++i) {
                    xf.point(&p.positions[i * 3], &part.primitive.positions[i * 3]);
                    if (p.normals.size() == n * 3) xf.vector(&p.normals[i * 3], &part.primitive.normals[i * 3]);
                    for (size_t k = 0; k < p.morphs.size(); ++k) {
                        if ((i + 1) * 3 <= p.morphs[k].deltas.size()) xf.vector(&p.morphs[k].deltas[i * 3], &part.primitive.morphs[k].deltas[i * 3]);
                    }
                }
                if (auto it = overrides.find(lower(p.name)); it != overrides.end()) {
                    part.material_owner = it->second;
                } else {
                    for (const auto& [prim, mat] : shape->bindings) {
                        if (lower(prim) != lower(p.name)) continue;
                        if (auto m = named(mat, type_ids::ScenegraphTxmt, local)) part.material_owner = std::make_shared<sg::Collection>(std::move(*m));
                        break;
                    }
                }
                if (part.material_owner) part.material = part.material_owner->first(sg::block::Material);
                if (!part.material) continue; // unbound primitives are helpers
                out.push_back(std::move(part));
            }
        }
    }

    // Every shape of a CRES, placed by the tree's transforms.
    void add_cres(const ResourceKey& key, const std::string& category,
        const std::map<std::string, std::shared_ptr<sg::Collection>>& overrides, std::vector<Part>& out)
    {
        auto c = collection(key);
        const sg::Block* root = c ? c->first(sg::block::ResourceNode) : nullptr;
        if (!root) {
            ++m_missing;
            return;
        }
        const uint32_t group = key.group;
        std::function<void(const sg::Block&, const SimTransform&, int)> walk = [&](const sg::Block& node, const SimTransform& parent, int depth) {
            if (depth > 64) return;
            for (const sg::Ref& r : node.children) {
                if (r.kind != sg::Ref::Kind::Internal || r.index < 0 || static_cast<size_t>(r.index) >= c->blocks.size()) continue;
                const sg::Block& child = c->blocks[static_cast<size_t>(r.index)];
                if (&child == &node) continue;
                const SimTransform xf = child.has_transform ? parent * SimTransform::from(child.transform) : parent;
                if (child.type == sg::block::ShapeRefNode) {
                    for (const sg::Ref& s : child.shapes) {
                        if (auto k = c->link(s, group); k && k->type == type_ids::ScenegraphShpe) add_shape(*k, xf, category, overrides, out);
                    }
                }
                if (child.type == sg::block::ShapeRefNode || child.type == sg::block::TransformNode) walk(child, xf, depth + 1);
            }
        };
        walk(*root, SimTransform{}, 0);
    }

    // One outfit entry: a skin entry (GZPS) or a shape/CRES key.
    void add_entry(const std::string& category, const ResourceKey& key, std::vector<Part>& out)
    {
        static const std::map<std::string, std::shared_ptr<sg::Collection>> kNone;
        if (key.type == type_ids::ScenegraphShpe) return add_shape(key, SimTransform{}, category, kNone, out);
        if (key.type == type_ids::ScenegraphCres) return add_cres(key, category, kNone, out);
        // Painted overlays (eyebrows, makeup, stubble): a texture laid over
        // the face's, in its layer's order (assemble_sim does the laying).
        if (key.type == type_ids::TextureOverlay) {
            auto d = read(key);
            std::string e;
            auto entry = d ? PropertySet::parse(*d, e) : std::nullopt;
            const std::vector<ResourceKey> keys = key_list(key);
            const auto idx = entry ? parse_int(entry->get("materialkeyidx")) : std::nullopt;
            auto m = idx && *idx >= 0 && static_cast<size_t>(*idx) < keys.size() ? collection(keys[static_cast<size_t>(*idx)]) : std::nullopt;
            const sg::Block* mat = m ? m->first(sg::block::Material) : nullptr;
            const std::string* texture = mat ? mat->property("stdMatBaseTextureName") : nullptr;
            if (!texture || texture->empty()) {
                ++m_missing;
                return;
            }
            paint.emplace_back(parse_int(entry->get("layer")).value_or(0), *texture);
            return;
        }
        // Mesh overlays (glasses, beards) are written like the parts.
        if (key.type != type_ids::SkinEntry && key.type != type_ids::MeshOverlay) return;
        auto d = read(key);
        std::string e;
        auto entry = d ? PropertySet::parse(*d, e) : std::nullopt;
        if (!entry) {
            ++m_missing;
            return;
        }
        const std::vector<ResourceKey> keys = key_list(key);
        auto key_of = [&](const std::string& prefix) -> std::optional<ResourceKey> {
            if (auto idx = parse_int(entry->get(prefix + "keyidx")); idx && *idx >= 0 && static_cast<size_t>(*idx) < keys.size()) {
                const ResourceKey& k = keys[static_cast<size_t>(*idx)];
                if (k.type != 0) return k;
                return std::nullopt;
            }
            if (const std::string* type = entry->get(prefix + "restypeid")) {
                return ResourceKey{parse_u32(type), parse_u32(entry->get(prefix + "groupid")), parse_u32(entry->get(prefix + "id")), 0};
            }
            return std::nullopt;
        };
        std::map<std::string, std::shared_ptr<sg::Collection>> overrides;
        const int count = parse_int(entry->get("numoverrides")).value_or(0);
        for (int i = 0; i < count && i < 64; ++i) {
            const std::string* subset = entry->get(std::format("override{}subset", i));
            const auto mk = key_of(std::format("override{}resource", i));
            if (!subset || !mk) continue;
            if (auto m = collection(*mk); m && m->first(sg::block::Material)) overrides[lower(*subset)] = std::make_shared<sg::Collection>(std::move(*m));
        }
        if (const auto shape = key_of("shape"); shape && shape->type == type_ids::ScenegraphShpe && read(*shape)) {
            return add_shape(*shape, SimTransform{}, category, overrides, out);
        }
        if (const auto res = key_of("resource")) {
            if (res->type == type_ids::ScenegraphCres) return add_cres(*res, category, overrides, out);
            if (res->type == type_ids::ScenegraphShpe) return add_shape(*res, SimTransform{}, category, overrides, out);
        }
        ++m_missing;
    }

    // A texture decoded to RGBA (local copies in the character file first).
    bool texture(const std::string& name, std::vector<uint8_t>& rgba, int& w, int& h)
    {
        std::string bare = sg::strip_name_prefix(name);
        if (!ends_with(lower(bare), "_txtr")) bare += "_txtr";
        std::string e;
        if (m_character || !m_textures) return m_library.load_texture(bare, rgba, w, h, e, m_character);
        // The game's own textures are kept decoded: Create a Sim builds a
        // Sim for every picture in its bins, mostly from the same few.
        const std::string key = lower(bare);
        if (auto it = m_textures->images.find(key); it != m_textures->images.end()) {
            rgba = it->second->rgba;
            w = it->second->width;
            h = it->second->height;
            return true;
        }
        if (!m_library.load_texture(bare, rgba, w, h, e, nullptr)) return false;
        constexpr size_t kBudget = size_t{256} << 20;
        if (m_textures->bytes + rgba.size() > kBudget) {
            m_textures->images.clear();
            m_textures->bytes = 0;
        }
        m_textures->images.emplace(key, std::make_shared<const SimBuilder::TextureCache::Image>(SimBuilder::TextureCache::Image{rgba, w, h}));
        m_textures->bytes += rgba.size();
        return true;
    }

    void cache_textures(SimBuilder::TextureCache* cache) { m_textures = cache; }

    int missing() const { return m_missing; }
    // The painted overlays' textures, by layer (lowest first once sorted).
    std::vector<std::pair<int, std::string>> paint;

private:
    const ResourceIndex& m_resources;
    ModelLibrary& m_library;
    const DbpfPackage* m_character;
    LowKeys& m_low_keys;
    SimBuilder::TextureCache* m_textures = nullptr;
    int m_missing = 0;
};

// Lays `layer` over `base` (scaled to the base's size), by the layer's alpha.
void composite_over(std::vector<uint8_t>& base, int bw, int bh, const std::vector<uint8_t>& layer, int lw, int lh)
{
    for (int y = 0; y < bh; ++y) {
        const int sy = y * lh / bh;
        for (int x = 0; x < bw; ++x) {
            const int sx = x * lw / bw;
            const uint8_t* s = &layer[(static_cast<size_t>(sy) * lw + sx) * 4];
            uint8_t* d = &base[(static_cast<size_t>(y) * bw + x) * 4];
            const float a = s[3] / 255.0f;
            for (int c = 0; c < 3; ++c) d[c] = static_cast<uint8_t>(d[c] * (1 - a) + s[c] * a + 0.5f);
            d[3] = std::max(d[3], s[3]);
        }
    }
}

} // namespace

// ---------------------------------------------------------------- skeleton

int SimSkeleton::find(std::string_view name) const
{
    for (size_t i = 0; i < bones.size(); ++i) {
        if (lower(bones[i].name) == lower(std::string(name))) return static_cast<int>(i);
    }
    return -1;
}

SimSkeleton SimSkeleton::from(const sg::Collection& cres)
{
    SimSkeleton s;
    const sg::Block* root = cres.first(sg::block::ResourceNode);
    if (!root) return s;
    std::function<void(const sg::Block&, const SimTransform&, int, int)> walk = [&](const sg::Block& node, const SimTransform& parent, int parent_bone, int depth) {
        if (depth > 128) return;
        for (const sg::Ref& r : node.children) {
            if (r.kind != sg::Ref::Kind::Internal || r.index < 0 || static_cast<size_t>(r.index) >= cres.blocks.size()) continue;
            const sg::Block& child = cres.blocks[static_cast<size_t>(r.index)];
            if (&child == &node) continue;
            // Joints are transform nodes, and shape nodes that name a joint
            // (some doors hang their leaf on one).
            const bool shape_joint = child.type == sg::block::ShapeRefNode && child.has_transform && child.bone_id >= 0 && child.bone_id < 1024;
            if (child.type != sg::block::TransformNode && !shape_joint) continue;
            Bone b;
            b.name = child.name;
            b.parent = parent_bone;
            b.bone_id = child.bone_id;
            b.local = child.transform;
            for (const sg::Ref& x : child.extensions) {
                if (x.kind != sg::Ref::Kind::Internal || x.index < 0 || static_cast<size_t>(x.index) >= cres.blocks.size()) continue;
                const sg::Block& ext = cres.blocks[static_cast<size_t>(x.index)];
                if (ext.type == sg::block::BoneDataExtension) std::memcpy(b.orientation, ext.joint_orientation, sizeof b.orientation);
            }
            b.world = parent * SimTransform::from(child.transform);
            s.bones.push_back(b);
            walk(child, b.world, static_cast<int>(s.bones.size()) - 1, depth + 1);
        }
    };
    walk(*root, SimTransform{}, -1, 0);
    return s;
}

std::unordered_map<uint32_t, std::filesystem::path> character_files_by_guid(const std::filesystem::path& characters_folder)
{
    constexpr size_t kGuidOffset = 0x5C;
    std::unordered_map<uint32_t, std::filesystem::path> out;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(characters_folder, ec)) {
        if (!entry.is_regular_file(ec) || lower(entry.path().extension().string()) != ".package") continue;
        std::string e;
        auto package = DbpfPackage::open(entry.path(), e);
        if (!package) continue;
        for (const DbpfEntry& en : package->entries()) {
            if (en.key.type != type_ids::ObjectDefinition) continue;
            auto d = package->read(en, e);
            if (d && d->size() >= kGuidOffset + 4) {
                uint32_t guid = 0;
                std::memcpy(&guid, d->data() + kGuidOffset, 4);
                out.emplace(guid, entry.path());
            }
            break;
        }
    }
    return out;
}

std::filesystem::path person_character_file(std::span<const uint8_t> record,
    const std::unordered_map<uint32_t, std::filesystem::path>& by_guid)
{
    for (size_t i = 0; i + 4 <= record.size(); ++i) {
        uint32_t v = 0;
        std::memcpy(&v, record.data() + i, 4);
        if (v == 0 || v == 0xFFFFFFFF) continue;
        if (auto it = by_guid.find(v); it != by_guid.end()) return it->second;
    }
    return {};
}

// ---------------------------------------------------------------- animation

std::string SimRig::idle_animation() const
{
    switch (age) {
    case 'b': return {};
    case 'p': return "p-idle-neutral-breatheLoop_anim";
    case 'c': return "c-idle-neutral-armsSide-wtC-breatheLoop_anim";
    default: return "a-idle-neutral-armsSide-wtC-breatheLoop_anim";
    }
}

std::string SimRig::swim_animation() const
{
    if (age == 'b' || age == 'p') return {};
    if (age == 'c') return "c-swimslow_anim";
    return gender == 'f' ? "a-female-swimslow_anim" : "a-male-swimslow_anim"; // elders too
}

std::string SimRig::walk_animation() const
{
    const char* g = gender == 'f' ? "female" : "male";
    switch (age) {
    case 'b':
    case 'p': return {}; // babies are carried; toddlers have no walk of their own
    case 'c': return "c-walk-alt0-normal_anim";
    case 'e': return std::format("e-{}-walk-alt0-normal_anim", g);
    default: return std::format("a-{}-walk-alt0-normal_anim", g);
    }
}

namespace {

struct V3 {
    float x = 0, y = 0, z = 0;
    V3 operator+(V3 b) const { return {x + b.x, y + b.y, z + b.z}; }
    V3 operator-(V3 b) const { return {x - b.x, y - b.y, z - b.z}; }
    V3 operator*(float k) const { return {x * k, y * k, z * k}; }
};
float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
float length(V3 a) { return std::sqrt(dot(a, a)); }
V3 normalized(V3 a)
{
    const float l = length(a);
    return l > 1e-12f ? a * (1 / l) : V3{};
}
V3 position(const SimTransform& t) { return {t.m[0][3], t.m[1][3], t.m[2][3]}; }

// Euler angles in degrees, applied X then Y then Z, as a quaternion.
void euler_quaternion(float x, float y, float z, float q[4])
{
    const float k = std::numbers::pi_v<float> / 360;
    const float sx = std::sin(x * k), cx = std::cos(x * k);
    const float sy = std::sin(y * k), cy = std::cos(y * k);
    const float sz = std::sin(z * k), cz = std::cos(z * k);
    q[0] = cz * cy * sx - sz * cx * sy;
    q[1] = cz * cx * sy + sz * cy * sx;
    q[2] = sz * cx * cy - cz * sx * sy;
    q[3] = cz * cx * cy + sz * sx * sy;
}

// A node's transform relative to its parent at `tick`: keyed values where
// the animation has them, else `rest`. A keyed rotation is turned by the
// joint's orientation (`orientation` after the keyed angles).
// Keyed positions are taken `scale` times (a teen playing an adult's
// animation).
SimTransform animated(std::string_view name, const sg::Transform& rest, const float orientation[4], const Animation& a, float tick,
    Animation::Skeletons which = Animation::Skeletons::Any, int target = -1, float scale = 1)
{
    sg::Transform t = rest;
    if (const AnimationChannel* r = a.find(name, AnimationChannel::Rotation, 3, which, target); r && r->kind == AnimationChannel::EulerDegrees) {
        float e[4];
        euler_quaternion(r->sample(0, tick), r->sample(1, tick), r->sample(2, tick), e);
        const float* o = orientation;
        // t.q = o * e
        t.q[0] = o[3] * e[0] + o[0] * e[3] + o[1] * e[2] - o[2] * e[1];
        t.q[1] = o[3] * e[1] - o[0] * e[2] + o[1] * e[3] + o[2] * e[0];
        t.q[2] = o[3] * e[2] + o[0] * e[1] - o[1] * e[0] + o[2] * e[3];
        t.q[3] = o[3] * e[3] - o[0] * e[0] - o[1] * e[1] - o[2] * e[2];
    }
    if (const AnimationChannel* p = a.find(name, AnimationChannel::Position, 3, which, target); p && p->kind == AnimationChannel::Vector) {
        for (int i = 0; i < 3; ++i) t.t[i] = p->sample(static_cast<size_t>(i), tick) * scale;
    }
    return SimTransform::from(t);
}

class Poser {
public:
    Poser(const SimSkeleton& s, const Animation& a, float tick, std::vector<SimTransform>& world, float scale = 1)
        : m_s(s), m_a(a), m_tick(tick), m_world(world), m_scale(scale)
    {
    }

    // Two-bone IK: turns `upper` so the middle joint lies toward the pole at
    // the distance that lets `middle` reach the target, then turns `middle`
    // onto it; the end bone takes the orientation of `orient` when the
    // animation turns it.
    // `goal_at`, when given, stands in for the target's position.
    void solve(std::string_view upper, std::string_view middle, std::string_view end, const std::string& target, const std::string& pole,
        const std::string& orient, const V3* goal_at = nullptr)
    {
        if (!goal_at && !m_a.find(target, AnimationChannel::Position)) return;
        const int a = m_s.find(upper), m = m_s.find(middle), e = m_s.find(end);
        if (a < 0 || m < 0 || e < 0) return;
        std::optional<SimTransform> goal;
        if (goal_at) {
            goal.emplace();
            goal->m[0][3] = goal_at->x;
            goal->m[1][3] = goal_at->y;
            goal->m[2][3] = goal_at->z;
        } else {
            goal = node(target);
        }
        if (!goal) return;
        const V3 rest_a = position(bone(a).world), rest_m = position(bone(m).world), rest_e = position(bone(e).world);
        const float len_a = length(rest_m - rest_a), len_b = length(rest_e - rest_m);
        if (len_a < 1e-5f || len_b < 1e-5f) return;
        const V3 pa = position(w(a));
        // Most animations key a target in their own space; some (teens'
        // idles, for their second hand targets) key it from its skeleton
        // parent instead. The animation's IK chains say which, and aren't
        // read, so a target out of the limb's reach that its parent's space
        // brings within it is taken from there (and its turn with it).
        if (!goal_at && !framed(target) && length(position(*goal) - pa) > (len_a + len_b) * 1.3f) {
            if (const int t = m_s.find(target); t >= 0 && bone(t).parent >= 0) {
                const SimTransform alt = from_parent(t, target);
                if (length(position(alt) - pa) <= (len_a + len_b) * 1.3f) {
                    m_from_parent.insert(target);
                    goal = alt;
                }
            }
        }
        std::optional<V3> pole_at;
        if (m_a.find(pole, AnimationChannel::Position)) {
            if (const auto p = node(pole)) pole_at = position(*p);
        }
        // The end takes the target's turn as it is: it is keyed in the end
        // bone's own frame. (Taken relative to the two rest poses, it bent
        // the hands up at the wrist.)
        std::optional<SimTransform> turn;
        if (m_s.find(orient) >= 0 && m_a.find(orient, AnimationChannel::Rotation)) turn = node(orient);
        reach(a, m, e, position(*goal), pole_at, turn ? &*turn : nullptr);
    }

    // The limbs the animation's IK chains move, as the game does: each
    // chain's end reaches for its targets, blended by their contact
    // weights, each keyed in its own frame (the animation's space, a joint
    // of the Sim, or a node of the IK object); its middle joint bends
    // toward the pole, keyed from the chain's twist joint. Returns the end
    // bones it posed.
    std::vector<int> chains(const IkObjectFrame* ik_object)
    {
        std::vector<int> done;
        if (m_a.ik_chains.empty()) return done;
        std::unordered_map<uint32_t, std::string> names;
        for (const AnimationChannel& c : m_a.channels) {
            if (m_a.sim_target(c.target)) names.emplace(crc32_mpeg2(c.name), c.name);
        }
        auto name_of = [&](uint32_t h) -> const std::string* {
            const auto it = names.find(h);
            return it == names.end() ? nullptr : &it->second;
        };
        auto joint = [&](uint32_t h) {
            if (!h) return -1;
            if (m_joint_hashes.empty()) {
                for (const SimSkeleton::Bone& b : m_s.bones) m_joint_hashes.push_back(crc32_mpeg2(b.name));
            }
            for (size_t i = 0; i < m_joint_hashes.size(); ++i) {
                if (m_joint_hashes[i] == h) return static_cast<int>(i);
            }
            return -1;
        };
        for (const Animation::IkChain& chain : m_a.ik_chains) {
            if (!m_a.sim_target(chain.target)) continue;
            const int a = joint(chain.begin), e = joint(chain.end);
            if (a < 0 || e < 0) continue;
            // The joint it bends at: the elbow or knee between them (the
            // arm has a bicep and wrist joint in between too).
            int m = -1;
            bool reaches = false;
            for (int b = bone(e).parent; b >= 0; b = bone(b).parent) {
                if (b == a) {
                    reaches = true;
                    break;
                }
                const std::string& n = bone(b).name;
                if (m < 0 && (n.find("forearm") != std::string::npos || n.find("calf") != std::string::npos)) m = b;
            }
            if (!reaches) continue;
            if (m < 0) m = bone(e).parent;
            if (m == a) continue; // two-bone limbs only
            // Where each target puts the end, and how much it counts.
            V3 sum{0, 0, 0};
            float total = 0;
            std::optional<SimTransform> turn; // the heaviest target's turn
            float heaviest = -1;
            float blended[3][3] = {}; // the targets' turns, by weight
            for (const Animation::IkTarget& g : chain.targets) {
                const std::string* at = name_of(g.translation);
                if (!at) continue;
                float weight = 1;
                if (const std::string* c = name_of(g.contact)) {
                    if (const AnimationChannel* ch = m_a.find(*c, 3, 1)) weight = std::clamp(ch->sample(0, m_tick), 0.0f, 1.0f);
                }
                if (chain.targets.size() == 1) weight = 1;
                std::optional<SimTransform> frame;
                switch (g.type) {
                case 0: frame.emplace(); break;
                case 1:
                    if (const int j = joint(g.bone); j >= 0) frame = w(j);
                    break;
                case 2:
                    if (ik_object && *ik_object) frame = (*ik_object)(g.bone, g.bone_mirror);
                    break;
                default: break;
                }
                if (!frame) continue;
                // Where from the translation channel, the turn from the
                // rotation channel (a thigh target keys them on two: a
                // position-only "_noxyzoffset" one and the hand control's
                // own), then the second rotation on top.
                SimTransform local = keyed(*at);
                if (const std::string* r = name_of(g.rotation); r && *r != *at) {
                    const SimTransform turn = keyed(*r);
                    for (int i = 0; i < 3; ++i) {
                        for (int j = 0; j < 3; ++j) local.m[i][j] = turn.m[i][j];
                    }
                }
                SimTransform goal = *frame * local;
                if (const std::string* r2 = name_of(g.rotation2)) goal = goal * keyed(*r2);
                if (weight > heaviest) heaviest = weight, turn = goal;
                {
                    // Turns blend as their positions do (taking the heaviest
                    // alone snapped the hand round as one target took over).
                    const SimTransform gt = turn_of(goal);
                    for (int i = 0; i < 3; ++i) {
                        for (int j = 0; j < 3; ++j) blended[i][j] += gt.m[i][j] * weight;
                    }
                }
                const V3 p = position(goal);
                sum = sum + p * weight;
                total += weight;
            }
            if (!turn) continue;
            if (total > 1e-4f && chain.targets.size() > 1) {
                // Back to a turn: the blend's axes made square again.
                V3 x{blended[0][0], blended[1][0], blended[2][0]}, y{blended[0][1], blended[1][1], blended[2][1]};
                x = normalized(x);
                y = normalized(y - x * dot(y, x));
                const V3 zb{blended[0][2], blended[1][2], blended[2][2]};
                const V3 z = dot(cross(x, y), zb) < 0 ? cross(x, y) * -1.0f : cross(x, y); // a mirrored frame stays mirrored
                if (length(x) > 0.5f && length(y) > 0.5f) {
                    const V3 cols[3] = {x, y, z};
                    for (int c = 0; c < 3; ++c) {
                        turn->m[0][c] = cols[c].x;
                        turn->m[1][c] = cols[c].y;
                        turn->m[2][c] = cols[c].z;
                    }
                }
            }
            V3 goal = total > 1e-4f ? sum * (1 / total) : position(*turn);
            // The chain's own weight: how far it follows its targets
            // rather than the limb's keyed (or resting) pose.
            if (const std::string* wn = name_of(chain.weight)) {
                if (const AnimationChannel* ch = m_a.find(*wn, 4, 1)) {
                    const float k = std::clamp(ch->sample(0, m_tick), 0.0f, 1.0f);
                    const V3 fk = position(w(e));
                    goal = fk + (goal - fk) * k;
                    if (k < 1e-3f) {
                        done.push_back(e);
                        continue;
                    }
                }
            }
            std::optional<V3> pole;
            if (const std::string* pn = name_of(chain.twist)) {
                SimTransform frame;
                if (const int j = joint(chain.twist_bone); j >= 0) frame = w(j);
                if (m_a.find(*pn, AnimationChannel::Position)) pole = position(frame * keyed(*pn));
            }
            reach(a, m, e, goal, pole, &*turn);
            done.push_back(e);
        }
        return done;
    }

private:
    // A limb's IK as the game solves it (Body Shop's cIKStrategy7DOF, the
    // engine the game shares): limb joints point along +Y; the upper joint
    // (shoulder, hip) swings so the middle joint lies toward the pole at
    // the distance that lets the end reach `goal`; the middle joint
    // (elbow, knee) is a hinge, bending about its own X axis alone; the end
    // takes `orient`'s turn. The arm's twist joints share the twist, so the
    // skin doesn't wring: the bicep takes 65% of the shoulder's twist and
    // the wrist 75% of the hand's.
    void reach(int a, int m, int e, V3 goal, std::optional<V3> pole, const SimTransform* orient)
    {
        // The chain from `a` to `e`; the twist joints are the ones just
        // above the middle and the end (the bicep and wrist) if any.
        std::vector<int> path;
        for (int b = e; b >= 0; b = bone(b).parent) {
            path.insert(path.begin(), b);
            if (b == a) break;
        }
        if (path.empty() || path.front() != a) return;
        const auto mi = std::find(path.begin(), path.end(), m);
        if (mi == path.end() || mi == path.begin() || mi + 1 == path.end()) return;
        const int upper_twist = *(mi - 1) != a ? *(mi - 1) : -1;
        const int lower_twist = path[path.size() - 2] != m ? path[path.size() - 2] : -1;

        const V3 rest_a = position(bone(a).world), rest_m = position(bone(m).world), rest_e = position(bone(e).world);
        const float len_a = length(rest_m - rest_a), len_b = length(rest_e - rest_m);
        if (len_a < 1e-5f || len_b < 1e-5f) return;
        // The hand's wanted turn, before the arm moves: the animation's
        // own, else the one it has now relative to the forearm.
        const SimTransform hand_from_forearm = turn_of(w(m)).inverse() * turn_of(w(e));
        const V3 s = position(w(a));
        const V3 to_goal = goal - s;
        const float d = std::clamp(length(to_goal), std::fabs(len_a - len_b) + 1e-3f, len_a + len_b - 1e-3f);
        const V3 u = normalized(to_goal);
        if (length(u) == 0) return;
        V3 bend = pole ? *pole - s : position(w(m)) - s;
        V3 v = bend - u * dot(bend, u);
        if (dot(v, v) < 1e-8f) {
            v = position(w(m)) - s;
            v = v - u * dot(v, u);
        }
        if (dot(v, v) < 1e-8f) v = cross(u, V3{1, 0, 0});
        v = normalized(v);
        // The shoulder's angle off the line to the goal, toward the pole.
        const float ca = std::clamp((len_a * len_a + d * d - len_b * len_b) / (2 * len_a * d), -1.0f, 1.0f);
        const V3 dir = normalized(u * ca + v * std::sqrt(1 - ca * ca));
        // The hinge's frame: Y along the upper bone, Z toward the goal's
        // side (a hinge turn about X takes Y toward Z), X = Y x Z.
        const V3 tip = s + u * d;
        const V3 elbow = s + dir * len_a;
        V3 z = (tip - elbow) - dir * dot(tip - elbow, dir);
        if (dot(z, z) < 1e-10f) z = v * -1.0f;
        z = normalized(z);
        const V3 x = normalized(cross(dir, z));
        SimTransform frame; // upper bone's world turn, twist and all
        const V3 cols[3] = {x, dir, z};
        for (int c = 0; c < 3; ++c) {
            frame.m[0][c] = cols[c].x;
            frame.m[1][c] = cols[c].y;
            frame.m[2][c] = cols[c].z;
        }
        if (upper_twist >= 0) {
            // The upper joint's own turn in its parent's frame (its rest
            // turn included); its Y angle, as Z-Y-X angles, is the twist.
            SimTransform parent;
            if (bone(a).parent >= 0) parent = turn_of(w(bone(a).parent));
            const SimTransform rest = turn_of(SimTransform::from(sg::Transform{{0, 0, 0}, {bone(a).local.q[0], bone(a).local.q[1], bone(a).local.q[2], bone(a).local.q[3]}}));
            const SimTransform rel = (parent * rest).inverse() * frame;
            const float beta = std::atan2(-rel.m[2][0], std::sqrt(rel.m[0][0] * rel.m[0][0] + rel.m[1][0] * rel.m[1][0]));
            set_turn(a, frame * about_y(-0.65f * beta));
            set_turn(upper_twist, frame);
        } else {
            set_turn(a, frame);
        }
        // The elbow (knee) bends about its X axis alone.
        const float cm = std::clamp((len_a * len_a + len_b * len_b - d * d) / (2 * len_a * len_b), -1.0f, 1.0f);
        const float theta = std::numbers::pi_v<float> - std::acos(cm);
        const float xa[3] = {1, 0, 0}, o[3] = {0, 0, 0};
        const SimTransform lower = frame * SimTransform::rotation(xa, theta, o);
        set_turn(m, lower);
        const SimTransform hand = orient ? turn_of(*orient) : lower * hand_from_forearm;
        if (lower_twist >= 0) {
            // The hand's turn from the forearm, as Y-Z-X angles: its Y
            // angle (about the forearm) is the twist, 75% of it the wrist's.
            const SimTransform rel = lower.inverse() * hand;
            const float b = std::atan2(-rel.m[2][0], rel.m[0][0]);
            set_turn(lower_twist, lower * about_y(0.75f * b));
        }
        set_turn(e, hand);
        if (trace) {
            IkTrace t;
            t.end = bone(e).name;
            t.goal = {goal.x, goal.y, goal.z};
            if (pole) t.pole = {pole->x, pole->y, pole->z}, t.has_pole = true;
            const V3 got = position(w(e));
            t.reached = {got.x, got.y, got.z};
            trace->push_back(std::move(t));
        }
    }

public:
    std::vector<IkTrace>* trace = nullptr; // the lab's record of each solve, when it asks

private:
    static SimTransform turn_of(const SimTransform& t)
    {
        SimTransform r = t;
        for (int i = 0; i < 3; ++i) r.m[i][3] = 0;
        // Unscaled: a teen's (or a mirrored) frame keeps unit axes.
        for (int c = 0; c < 3; ++c) {
            const float l = std::sqrt(r.m[0][c] * r.m[0][c] + r.m[1][c] * r.m[1][c] + r.m[2][c] * r.m[2][c]);
            if (l > 1e-8f) {
                for (int i = 0; i < 3; ++i) r.m[i][c] /= l;
            }
        }
        return r;
    }

    static SimTransform about_y(float radians)
    {
        const float ya[3] = {0, 1, 0}, o[3] = {0, 0, 0};
        return SimTransform::rotation(ya, radians, o);
    }

    // Turns joint `b` (and what hangs off it) about itself to world turn `r`.
    void set_turn(int b, const SimTransform& r)
    {
        SimTransform turn = r * turn_of(w(b)).inverse();
        const V3 at = position(w(b));
        const float p[3] = {at.x, at.y, at.z};
        float moved[3];
        turn.vector(p, moved);
        for (int i = 0; i < 3; ++i) turn.m[i][3] = p[i] - moved[i];
        turn_under(b, turn);
    }

    const SimSkeleton::Bone& bone(int i) const { return m_s.bones[static_cast<size_t>(i)]; }
    SimTransform& w(int i) { return m_world[static_cast<size_t>(i)]; }

    // A node's posed world transform: the skeleton's, or for an IK target
    // the skeleton lacks, placed from the animation alone.
    std::optional<SimTransform> node(const std::string& name)
    {
        // Hand and foot targets are keyed in the animation's own space (the
        // object's, for animations with one), whatever the skeleton hangs
        // them from; posing them from their skeleton parent puts them
        // somewhere else once the Sim turns.
        const bool target = name.find("control") != std::string::npos || name.find("_ik") != std::string::npos;
        if (const int i = m_s.find(name); i >= 0 && !(target && (m_a.find(name, AnimationChannel::Position) || m_a.find(name, AnimationChannel::Rotation)))) return w(i);
        if (!m_a.find(name, AnimationChannel::Position) && !m_a.find(name, AnimationChannel::Rotation)) return std::nullopt;
        if (m_from_parent.contains(name)) {
            if (const int i = m_s.find(name); i >= 0 && bone(i).parent >= 0) return from_parent(i, name);
        }
        // Keyed from a joint of the body (a jog's hands from the belly).
        if (const int j = framed(name); j >= 0) return w(j) * keyed(name);
        // Its turn (`rot`) too, as a joint of the skeleton: keyed angles
        // after the joint's own orientation.
        if (name.size() > 3 && name.ends_with("rot") && m_from_parent.contains(name.substr(0, name.size() - 3))) {
            const int ri = m_s.find(name);
            if (auto p = node(name.substr(0, name.size() - 3)); p && ri >= 0) return *p * animated(name, bone(ri).local, bone(ri).orientation, m_a, m_tick, Animation::Skeletons::Any, -1, m_scale);
        }
        SimTransform parent;
        if (name.size() > 3 && name.ends_with("rot")) {
            if (auto p = node(name.substr(0, name.size() - 3))) {
                parent = *p;
            } else if (const int root = m_s.find("root_trans"); root >= 0) {
                parent = w(root);
            }
        }
        return parent * keyed(name);
    }

    // A target keyed from its skeleton parent (the hips, `root_trans`), as
    // the skeleton's joint: keyed angles after the joint's orientation.
    // The animations' hands-behind-the-back sit a little inside the body
    // drawn here, so the hand is set 5 cm further out from the hips,
    // across the floor (its turn, the `rot` node under it, is unchanged).
    SimTransform from_parent(int i, const std::string& name)
    {
        const SimTransform& hips = w(bone(i).parent);
        SimTransform t = hips * animated(name, bone(i).local, bone(i).orientation, m_a, m_tick, Animation::Skeletons::Any, -1, m_scale);
        if (!name.ends_with("rot")) {
            const float dx = t.m[0][3] - hips.m[0][3], dy = t.m[1][3] - hips.m[1][3];
            const float out = std::sqrt(dx * dx + dy * dy);
            if (out > 1e-4f) {
                constexpr float kClear = 0.10f;
                t.m[0][3] += dx / out * kClear;
                t.m[1][3] += dy / out * kClear;
            }
        }
        return t;
    }

    // The joint the animation keys a target from, -1 for its own space.
    int framed(const std::string& name)
    {
        const uint32_t hash = m_a.target_frame(name);
        if (!hash) return -1;
        if (m_joint_hashes.empty()) {
            for (const SimSkeleton::Bone& b : m_s.bones) m_joint_hashes.push_back(crc32_mpeg2(b.name));
        }
        for (size_t i = 0; i < m_joint_hashes.size(); ++i) {
            if (m_joint_hashes[i] == hash) return static_cast<int>(i);
        }
        return -1;
    }

    // A node as the animation keys it, from nothing.
    SimTransform keyed(const std::string& name) const
    {
        static constexpr float kNone[4] = {0, 0, 0, 1};
        return animated(name, sg::Transform{}, kNone, m_a, m_tick, Animation::Skeletons::Any, -1, m_scale);
    }

    bool under(int b, int ancestor) const
    {
        for (; b >= 0; b = bone(b).parent) {
            if (b == ancestor) return true;
        }
        return false;
    }

    void turn_under(int top, const SimTransform& turn)
    {
        for (size_t b = 0; b < m_s.bones.size(); ++b) {
            if (under(static_cast<int>(b), top)) m_world[b] = turn * m_world[b];
        }
    }

    // Turns a bone and what hangs off it about `about` so `from` points along `to`.
    void aim(int b, V3 about, V3 from, V3 to)
    {
        from = normalized(from);
        to = normalized(to);
        const V3 axis = cross(from, to);
        if (dot(axis, axis) < 1e-12f) return;
        const float angle = std::acos(std::clamp(dot(from, to), -1.0f, 1.0f));
        const float ax[3] = {axis.x, axis.y, axis.z}, at[3] = {about.x, about.y, about.z};
        turn_under(b, SimTransform::rotation(ax, angle, at));
    }

    const SimSkeleton& m_s;
    const Animation& m_a;
    float m_tick;
    std::vector<SimTransform>& m_world;
    float m_scale = 1;
    std::vector<uint32_t> m_joint_hashes; // the skeleton's joints' name hashes, when asked
    std::unordered_set<std::string> m_from_parent; // targets keyed from their skeleton parent
};

} // namespace

// Lowers an arm left in its bind pose (out to the side) to hang down, as
// the built Sim's arms are, turned with the body it hangs from.
void hang_arm(const SimSkeleton& skeleton, std::vector<SimTransform>& world, const std::string& side, float sign)
{
    const int upper = skeleton.find(side + "_upperarm");
    const int fore = skeleton.find(side + "_forearm");
    if (upper < 0) return;
    const SimSkeleton::Bone& u = skeleton.bones[static_cast<size_t>(upper)];
    // How the body above the arm has moved from the rest pose.
    const SimTransform body = u.parent >= 0 ? world[static_cast<size_t>(u.parent)] * skeleton.bones[static_cast<size_t>(u.parent)].world.inverse() : SimTransform{};
    float shoulder[3];
    u.world.translation_column(shoulder);
    const float y_axis[3] = {0, 1, 0}, x_axis[3] = {1, 0, 0};
    const SimTransform drop = SimTransform::rotation(y_axis, sign * kArmDrop * std::numbers::pi_v<float> / 180, shoulder);
    SimTransform lower_arm = drop;
    if (fore >= 0) {
        float elbow[3], at[3];
        skeleton.bones[static_cast<size_t>(fore)].world.translation_column(elbow);
        drop.point(elbow, at);
        lower_arm = SimTransform::rotation(x_axis, -kElbowBend * std::numbers::pi_v<float> / 180, at) * drop;
    }
    auto under = [&](int b, int ancestor) {
        for (; b >= 0; b = skeleton.bones[static_cast<size_t>(b)].parent) {
            if (b == ancestor) return true;
        }
        return false;
    };
    const SimTransform back = body.inverse();
    for (size_t b = 0; b < skeleton.bones.size(); ++b) {
        if (!under(static_cast<int>(b), upper)) continue;
        const SimTransform& turn = fore >= 0 && under(static_cast<int>(b), fore) ? lower_arm : drop;
        world[b] = body * turn * back * world[b];
    }
}

// How much of an animation's keyed positions a skeleton takes: a teen's
// (smaller) skeleton takes less of the adults' animations, and its own as
// keyed.
float position_scale(const SimSkeleton& skeleton, const Animation& animation)
{
    if (skeleton.scale == 1) return 1;
    const std::string& n = animation.name;
    const bool teens = n.size() >= 2 && (n[0] == 't' || n[0] == 'T') && (n[1] == '-' || n[1] == '2');
    return teens ? 1.0f : skeleton.scale;
}

std::vector<SimTransform> pose_skeleton(const SimSkeleton& skeleton, const Animation& animation, float tick, Animation::Skeletons which,
    const IkObjectFrame* ik_object, std::vector<IkTrace>* ik_trace)
{
    const float scale = which == Animation::Skeletons::Object ? 1.0f : position_scale(skeleton, animation);
    std::vector<SimTransform> world(skeleton.bones.size());
    // An object's skeleton moves by the target with its name where the
    // animation has one, else by any that isn't the Sim's (the game shares
    // object animations: a serving platter takes the dessert plate's carry).
    int target = -1;
    if (which == Animation::Skeletons::Object && !skeleton.bones.empty()) target = animation.target_named(skeleton.bones.front().name);
    for (size_t b = 0; b < skeleton.bones.size(); ++b) {
        const SimSkeleton::Bone& bone = skeleton.bones[b];
        const SimTransform local = animated(bone.name, bone.local, bone.orientation, animation, tick, which, target, scale);
        world[b] = bone.parent >= 0 ? world[static_cast<size_t>(bone.parent)] * local : local;
    }
    Poser poser(skeleton, animation, tick, world, scale);
    poser.trace = ik_trace;
    // The animation's own IK chains where it has them; the guesses below
    // for limbs it has none for.
    const std::vector<int> chained = which == Animation::Skeletons::Object ? std::vector<int>{} : poser.chains(ik_object);
    auto has_chain = [&](const std::string& end) {
        const int e = skeleton.find(end);
        return e >= 0 && std::find(chained.begin(), chained.end(), e) != chained.end();
    };
    for (const std::string side : {"l", "r"}) {
        if (!has_chain(side + "_foot")) {
            poser.solve(side + "_thigh", side + "_calf", side + "_foot", side + "_foot_ikctr", side + "_foot_ikpole", side + "_foot_ikctr");
        }
        if (has_chain(side + "_hand")) continue;
        // Arms the animation leaves to a hand target.
        if (!animation.find(side + "_upperarm", AnimationChannel::Rotation)) {
            // Animations key the hand to one of a few targets
            // (`_handcontrol0`, `_handcontrol1`, ...), each with a weight
            // (`_a`) saying how much it holds the hand: the heaviest leads
            // (teens' idles use only their second). One the animation turns
            // but doesn't place holds on to something it doesn't key, such
            // as the Sim's own lap when seated: rest the hand on the thigh
            // there, turned as that target is.
            std::string target;
            float heaviest = -1;
            for (int k = 0; k < 4; ++k) {
                const std::string name = std::format("{}_handcontrol{}", side, k);
                if (!animation.find(name, AnimationChannel::Position) && !animation.find(name, AnimationChannel::Rotation)) continue;
                const AnimationChannel* weight = animation.find(name + "_a", 3, 1);
                const float held = weight ? weight->sample(0, tick) : 0.5f;
                if (held > heaviest) heaviest = held, target = name;
            }
            if (target.empty()) {
                // Neither keyed nor led to a target (a toddler's look-up,
                // a book held in the other hand): the arm hangs at the side,
                // as Create a Sim's Sims stand when built, not out straight
                // as it was bound.
                hang_arm(skeleton, world, side, side == "r" ? 1.0f : -1.0f);
                continue;
            }
            const int thigh = skeleton.find(side + "_thigh"), calf = skeleton.find(side + "_calf");
            if (!animation.find(target, AnimationChannel::Position)) {
                if (thigh < 0 || calf < 0) continue;
                const V3 hip = position(world[static_cast<size_t>(thigh)]), knee = position(world[static_cast<size_t>(calf)]);
                const V3 lap = hip + (knee - hip) * 0.6f + V3{0, 0, 0.08f};
                poser.solve(side + "_upperarm", side + "_forearm", side + "_hand", target, side + "_hand_ikpole", target + "rot", &lap);
            } else {
                poser.solve(side + "_upperarm", side + "_forearm", side + "_hand", target, side + "_hand_ikpole", target + "rot");
            }
        }
    }
    return world;
}

std::vector<SimTransform> joint_transforms(const SimSkeleton& skeleton, const std::vector<SimTransform>& world)
{
    std::vector<SimTransform> out;
    for (size_t b = 0; b < skeleton.bones.size() && b < world.size(); ++b) {
        const int32_t id = skeleton.bones[b].bone_id;
        if (id < 0 || id > 1023) continue;
        if (static_cast<size_t>(id) >= out.size()) out.resize(static_cast<size_t>(id) + 1);
        out[static_cast<size_t>(id)] = world[b];
    }
    return out;
}

void skin_sim_mesh(const SimRig::Mesh& rig, const std::vector<SimTransform>& joints, ModelMesh& mesh, const std::vector<float>& shapes)
{
    const size_t n = rig.positions.size() / 3;
    if (n == 0 || rig.bones.size() != n * 4 || rig.weights.size() != n * 4 || mesh.vertices.size() != n * 8) return;
    // Geometry space -> joint space as bound -> posed joint in the world.
    std::vector<SimTransform> by_bone_id(std::min(joints.size(), rig.inverse_bind.size()));
    for (size_t j = 0; j < by_bone_id.size(); ++j) by_bone_id[j] = joints[j] * rig.inverse_bind[j];
    const bool normals = rig.normals.size() == n * 3;
    std::vector<float> shaped;
    for (size_t k = 0; k < shapes.size() && k < rig.shapes.size(); ++k) {
        const std::vector<float>& d = rig.shapes[k].deltas;
        if (shapes[k] == 0 || d.size() != rig.positions.size()) continue;
        if (shaped.empty()) shaped = rig.positions;
        for (size_t i = 0; i < d.size(); ++i) shaped[i] += d[i] * shapes[k];
    }
    const std::vector<float>& positions = shaped.empty() ? rig.positions : shaped;
    for (size_t i = 0; i < n; ++i) {
        const float* pos = &positions[i * 3];
        const float up[3] = {0, 0, 1};
        const float* nrm = normals ? &rig.normals[i * 3] : up;
        float sp[3] = {0, 0, 0}, sn[3] = {0, 0, 0}, total = 0;
        for (int k = 0; k < 4; ++k) {
            const int16_t b = rig.bones[i * 4 + k];
            const float wt = rig.weights[i * 4 + k];
            if (b < 0 || wt <= 0) continue;
            float tp[3], tn[3];
            if (static_cast<size_t>(b) < by_bone_id.size()) {
                by_bone_id[static_cast<size_t>(b)].point(pos, tp);
                by_bone_id[static_cast<size_t>(b)].vector(nrm, tn);
            } else {
                std::memcpy(tp, pos, sizeof tp);
                std::memcpy(tn, nrm, sizeof tn);
            }
            for (int c = 0; c < 3; ++c) {
                sp[c] += tp[c] * wt;
                sn[c] += tn[c] * wt;
            }
            total += wt;
        }
        float* v = &mesh.vertices[i * 8];
        if (total > 0) {
            for (int c = 0; c < 3; ++c) v[c] = sp[c] / total;
        } else {
            std::memcpy(v, pos, 3 * sizeof(float));
            std::memcpy(sn, nrm, sizeof sn);
        }
        const float l = std::sqrt(sn[0] * sn[0] + sn[1] * sn[1] + sn[2] * sn[2]);
        for (int c = 0; c < 3; ++c) v[3 + c] = l > 0 ? sn[c] / l : (c == 2 ? 1.0f : 0.0f);
    }
}

RootPlacement root_placement(const SimSkeleton& skeleton, const Animation& animation, float tick)
{
    RootPlacement out;
    // Sims' skeletons split the root into a moving and a turning node.
    int root = skeleton.find("root_rot");
    if (root < 0) root = skeleton.find("root");
    if (root < 0) return out;
    // The chain from the top down to the root, as animated.
    std::vector<int> chain;
    for (int b = root; b >= 0; b = skeleton.bones[static_cast<size_t>(b)].parent) chain.push_back(b);
    SimTransform world;
    for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
        const SimSkeleton::Bone& bone = skeleton.bones[static_cast<size_t>(*it)];
        world = world * animated(bone.name, bone.local, bone.orientation, animation, tick, Animation::Skeletons::Sim, -1, position_scale(skeleton, animation));
    }
    // Turned from the way the Sim faces at rest.
    const SimTransform turn = world * skeleton.bones[static_cast<size_t>(root)].world.inverse();
    const float ahead[3] = {0, 1, 0};
    float f[3];
    turn.vector(ahead, f);
    out.x = world.m[0][3];
    out.y = world.m[1][3];
    out.yaw = std::atan2(-f[0], f[1]);
    out.found = true;
    return out;
}

std::string mirrored_bone(std::string_view name)
{
    std::string out(name);
    if (out.size() > 2 && out[1] == '_' && (out[0] == 'l' || out[0] == 'r')) out[0] = out[0] == 'l' ? 'r' : 'l';
    return out;
}

void mirror_object_pose(const SimSkeleton& skeleton, const Animation& animation, std::vector<SimTransform>& world)
{
    // About its own middle, where its root joint rests: a car's is a tile
    // from its origin, and mirrored about that it jumped aside. How each
    // joint has moved is mirrored, not where it is: what the animation
    // doesn't move (the wheels, which have no counterpart) stays put. What
    // it moves from side to side on its own goes where it is, mirrored: a
    // pinball rests in its lane at the right, and its way over the table
    // mirrored from there ran outside the machine.
    const auto wanders = [&](const std::string& bone) {
        const AnimationChannel* at = animation.find(bone, AnimationChannel::Position, 1, Animation::Skeletons::Object);
        if (!at || at->kind != AnimationChannel::Vector || at->components.empty() || at->components[0].size() < 2) return false;
        const auto& keys = at->components[0];
        const auto [low, high] = std::minmax_element(keys.begin(), keys.end(), [](const auto& a, const auto& b) { return a.value < b.value; });
        return high->value - low->value > 0.01f;
    };
    const int root = skeleton.find("root_trans");
    const float middle = root < 0 ? 0 : skeleton.bones[static_cast<size_t>(root)].world.m[0][3];
    const size_t n = std::min(world.size(), skeleton.bones.size());
    std::vector<SimTransform> moved(n);
    for (size_t b = 0; b < n; ++b) moved[b] = world[b] * skeleton.bones[b].world.inverse();
    for (size_t b = 0; b < n; ++b) {
        const int m = skeleton.find(mirrored_bone(skeleton.bones[b].name));
        const bool alone = m < 0 || static_cast<size_t>(m) >= n || static_cast<size_t>(m) == b;
        SimTransform out;
        if (alone && wanders(skeleton.bones[b].name)) {
            for (int r = 0; r < 3; ++r) {
                for (int c = 0; c < 3; ++c) out.m[r][c] = (r == 0) != (c == 0) ? -world[b].m[r][c] : world[b].m[r][c];
                out.m[r][3] = r == 0 ? 2 * middle - world[b].m[r][3] : world[b].m[r][3];
            }
            world[b] = out;
            continue;
        }
        const SimTransform& from = moved[alone ? b : static_cast<size_t>(m)];
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) out.m[r][c] = (r == 0) != (c == 0) ? -from.m[r][c] : from.m[r][c];
            const float at = from.m[r][0] * 2 * middle + from.m[r][3];
            out.m[r][3] = r == 0 ? 2 * middle - at : at;
        }
        world[b] = out * skeleton.bones[b].world;
    }
}

void mirror_pose(const SimSkeleton& skeleton, std::vector<SimTransform>& world)
{
    // Bone b takes its counterpart's place reflected: M * world[m(b)] * M
    // with M flipping X, which negates the entries where exactly one of row
    // and column is X (and the X of the position).
    const std::vector<SimTransform> was = world;
    const size_t n = std::min(world.size(), skeleton.bones.size());
    for (size_t b = 0; b < n; ++b) {
        const std::string other = mirrored_bone(skeleton.bones[b].name);
        int m = other == skeleton.bones[b].name ? static_cast<int>(b) : skeleton.find(other);
        if (m < 0 || static_cast<size_t>(m) >= was.size()) m = static_cast<int>(b);
        const SimTransform& from = was[static_cast<size_t>(m)];
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 4; ++c) world[b].m[r][c] = (r == 0) != (c == 0) ? -from.m[r][c] : from.m[r][c];
        }
    }
}

namespace {
using Quat = std::array<float, 4>; // x, y, z, w

Quat multiply(const Quat& a, const Quat& b)
{
    return {a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1], a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
        a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3], a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]};
}
Quat conjugate(const Quat& q) { return {-q[0], -q[1], -q[2], q[3]}; }
V3 rotate(const Quat& q, V3 v)
{
    const Quat r = multiply(multiply(q, {v.x, v.y, v.z, 0}), conjugate(q));
    return {r[0], r[1], r[2]};
}

// The angles (degrees, X then Y then Z) euler_quaternion makes `q` from.
std::array<float, 3> quaternion_euler(const Quat& q)
{
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    const float r00 = 1 - 2 * (y * y + z * z), r10 = 2 * (x * y + w * z), r20 = 2 * (x * z - w * y);
    const float r21 = 2 * (y * z + w * x), r22 = 1 - 2 * (x * x + y * y);
    const float k = 180 / std::numbers::pi_v<float>;
    return {std::atan2(r21, r22) * k, std::asin(std::clamp(-r20, -1.0f, 1.0f)) * k, std::atan2(r10, r00) * k};
}

// A Sim bone's turn from its parent at the start of `a` (keyed, else at rest),
// and the channel that keys it.
Quat bone_turn(const SimSkeleton::Bone& bone, const Animation& a, AnimationChannel** keyed)
{
    *keyed = const_cast<AnimationChannel*>(a.find(bone.name, AnimationChannel::Rotation, 3, Animation::Skeletons::Sim));
    if (!*keyed || (*keyed)->kind != AnimationChannel::EulerDegrees) {
        *keyed = nullptr;
        return {bone.local.q[0], bone.local.q[1], bone.local.q[2], bone.local.q[3]};
    }
    float e[4];
    euler_quaternion((*keyed)->sample(0, 0), (*keyed)->sample(1, 0), (*keyed)->sample(2, 0), e);
    return multiply({bone.orientation[0], bone.orientation[1], bone.orientation[2], bone.orientation[3]}, {e[0], e[1], e[2], e[3]});
}

// Keys `bone` to turn `q` from its parent, for the whole animation.
void hold_turn(Animation& a, AnimationChannel* keyed, const SimSkeleton::Bone& bone, int body, const Quat& q)
{
    const Quat o{bone.orientation[0], bone.orientation[1], bone.orientation[2], bone.orientation[3]};
    const auto e = quaternion_euler(multiply(conjugate(o), q));
    if (!keyed) {
        AnimationChannel c;
        c.name = bone.name;
        c.target = body;
        c.attribute = AnimationChannel::Rotation;
        c.kind = AnimationChannel::EulerDegrees;
        a.channels.push_back(std::move(c));
        keyed = &a.channels.back();
    }
    keyed->components = {{{0, e[0]}}, {{0, e[1]}}, {{0, e[2]}}};
}
} // namespace

bool keyed_for_a_seat(const SimSkeleton& skeleton, const Animation& top)
{
    const int head = skeleton.find("head"), spine = skeleton.find("spine0");
    if (head < 0 || spine < 0) return false;
    // (Those made for standing stay within 15 degrees, near enough; those
    // for a seat, tipped back 23 degrees, make that up and more.)
    constexpr int kLooks = 4;
    constexpr float kBent = 16 * 0.0174533f;
    float lean = 0;
    for (int k = 0; k < kLooks; ++k) {
        const float tick = static_cast<float>(top.duration_ticks * k) / kLooks;
        const auto pose = pose_skeleton(skeleton, top, tick, Animation::Skeletons::Sim);
        const auto &h = pose[static_cast<size_t>(head)], &s = pose[static_cast<size_t>(spine)];
        lean += std::atan2(std::hypot(h.m[0][3] - s.m[0][3], h.m[1][3] - s.m[1][3]), h.m[2][3] - s.m[2][3]) / kLooks;
    }
    return lean >= kBent;
}

void stand_root_up(const SimSkeleton& skeleton, const Animation& top, Animation& layered)
{
    const int rr = skeleton.find("root_rot");
    if (rr < 0) return;
    // Only for an animation that keys what hangs from the root (the spine).
    bool spine = false;
    for (const SimSkeleton::Bone& b : skeleton.bones) {
        spine = spine || (b.parent == rr && top.find(b.name, AnimationChannel::Rotation, 3, Animation::Skeletons::Sim));
    }
    if (!spine) return;
    int body = 0;
    for (size_t t = 0; t < layered.targets.size(); ++t) {
        if (Animation::sim_body(layered.targets[t])) body = static_cast<int>(t);
    }
    const SimSkeleton::Bone& root = skeleton.bones[static_cast<size_t>(rr)];
    AnimationChannel* root_keyed = nullptr;
    const Quat held = bone_turn(root, layered, &root_keyed);
    if (!root_keyed) return;
    const Quat rest{root.local.q[0], root.local.q[1], root.local.q[2], root.local.q[3]};
    // The root's parents' turn, to the floor's space (the root turns about
    // its parent's own up).
    Quat parents{0, 0, 0, 1};
    for (int b = root.parent; b >= 0; b = skeleton.bones[static_cast<size_t>(b)].parent) {
        AnimationChannel* ignored = nullptr;
        parents = multiply(bone_turn(skeleton.bones[static_cast<size_t>(b)], layered, &ignored), parents);
    }
    // The root as the pose has it against standing: which way it faces, and
    // how far it leans.
    const Quat from_rest = multiply(multiply(parents, held), conjugate(multiply(parents, rest)));
    const V3 ahead = rotate(from_rest, {0, 1, 0});
    const float flat = std::hypot(ahead.x, ahead.y);
    if (flat < 0.7f) return; // lying down, not leaning: left as it is
    const float yaw = std::atan2(-ahead.x, ahead.y);
    const Quat upright = multiply(conjugate(parents), multiply(multiply({0, 0, std::sin(yaw / 2), std::cos(yaw / 2)}, parents), rest));
    hold_turn(layered, root_keyed, root, body, upright);
    // What hangs from the root that the animation leaves as the pose had it
    // (the hips, and the legs from them) stays where it was.
    const Quat back = multiply(conjugate(upright), held);
    for (const SimSkeleton::Bone& b : skeleton.bones) {
        if (b.parent != rr || top.find(b.name, AnimationChannel::Rotation, 3, Animation::Skeletons::Sim)) continue;
        AnimationChannel* keyed = nullptr;
        const Quat turn = bone_turn(b, layered, &keyed);
        hold_turn(layered, keyed, b, body, multiply(back, turn));
        auto* at = const_cast<AnimationChannel*>(layered.find(b.name, AnimationChannel::Position, 3, Animation::Skeletons::Sim));
        V3 t{b.local.t[0], b.local.t[1], b.local.t[2]};
        if (at && at->kind == AnimationChannel::Vector) t = {at->sample(0, 0), at->sample(1, 0), at->sample(2, 0)};
        const V3 moved = rotate(back, t);
        if (!at || at->kind != AnimationChannel::Vector) {
            AnimationChannel c;
            c.name = b.name;
            c.target = body;
            c.attribute = AnimationChannel::Position;
            c.kind = AnimationChannel::Vector;
            layered.channels.push_back(std::move(c));
            at = &layered.channels.back();
        }
        at->components = {{{0, moved.x}}, {{0, moved.y}}, {{0, moved.z}}};
    }
}

std::vector<SimTransform> object_joint_deltas(const SimSkeleton& skeleton, const Animation& animation, float tick, bool mirrored)
{
    auto world = pose_skeleton(skeleton, animation, tick, Animation::Skeletons::Object);
    // Mirrored, as the Sim's half of a mirrored pair is: the chair pulled
    // out to the other side.
    if (mirrored) mirror_object_pose(skeleton, animation, world);
    std::vector<SimTransform> out;
    for (size_t b = 0; b < skeleton.bones.size() && b < world.size(); ++b) {
        const int32_t id = skeleton.bones[b].bone_id;
        if (id < 0 || id > 1023) continue;
        if (static_cast<size_t>(id) >= out.size()) out.resize(static_cast<size_t>(id) + 1);
        out[static_cast<size_t>(id)] = world[b] * skeleton.bones[b].world.inverse();
    }
    return out;
}

void pose_object_mesh(const ModelMesh& rest, const std::vector<SimTransform>& deltas, ModelMesh& out)
{
    pose_object_mesh(rest, deltas, out, {});
}

namespace {
// Fills in the weights `animation` keys for the blend shapes `shapes`.
template <typename Shapes>
void key_weights(const Shapes& shapes, const Animation& animation, float tick, std::vector<float>& weights)
{
    weights.resize(shapes.size(), 0.0f);
    for (const AnimationChannel& c : animation.channels) {
        if (c.attribute != AnimationChannel::Weight || c.components.empty()) continue;
        for (size_t k = 0; k < shapes.size(); ++k) {
            const std::string& name = shapes[k].name;
            if (c.name.size() == name.size() &&
                std::equal(c.name.begin(), c.name.end(), name.begin(),
                    [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); })) {
                weights[k] = c.sample(0, tick);
            }
        }
    }
}
} // namespace

std::vector<float> object_morph_weights(const ModelMesh& mesh, const Animation& animation, float tick, const std::vector<float>& held)
{
    std::vector<float> weights = held;
    key_weights(mesh.morphs, animation, tick, weights);
    return weights;
}

std::vector<float> shape_weights(const SimRig::Mesh& rig, const Animation& animation, float tick)
{
    std::vector<float> weights;
    if (!rig.shapes.empty()) key_weights(rig.shapes, animation, tick, weights);
    return weights;
}

void pose_object_mesh(const ModelMesh& rest, const std::vector<SimTransform>& deltas, ModelMesh& out, const std::vector<float>& weights)
{
    out.vertices.resize(rest.vertices.size());
    const size_t n = rest.vertices.size() / 8;
    const bool morphed = std::any_of(weights.begin(), weights.end(), [](float w) { return w != 0.0f; });
    if (rest.joints.empty() && !morphed) {
        out.vertices = rest.vertices;
        return;
    }
    for (size_t i = 0; i < n; ++i) {
        float moved[8];
        const float* src = &rest.vertices[i * 8];
        if (morphed) {
            std::memcpy(moved, src, sizeof moved);
            for (size_t k = 0; k < weights.size() && k < rest.morphs.size(); ++k) {
                const std::vector<float>& d = rest.morphs[k].deltas;
                if (weights[k] == 0.0f || d.size() < (i + 1) * 3) continue;
                for (int a = 0; a < 3; ++a) moved[a] += weights[k] * d[i * 3 + a];
            }
            src = moved;
        }
        float* dst = &out.vertices[i * 8];
        if (rest.joints.empty()) {
            std::memcpy(dst, src, 8 * sizeof(float));
            continue;
        }
        const int16_t j = rest.joints.size() == 1 ? rest.joints[0] : rest.joints[i];
        if (j < 0 || static_cast<size_t>(j) >= deltas.size()) {
            std::memcpy(dst, src, 8 * sizeof(float));
            continue;
        }
        deltas[static_cast<size_t>(j)].point(src, dst);
        deltas[static_cast<size_t>(j)].vector(src + 3, dst + 3);
        dst[6] = src[6];
        dst[7] = src[7];
    }
}

namespace {

// A Sim's model from its parts: posed with arms at the sides, with bare skin
// of `tone` under clothes and each part's textures layered. `age_flag` is the
// game's age bit (1 toddler, 2 child, 4 teen, 8 adult, 16 elder, 32 baby).
// Teens share the adults' skeleton, but their bodies are made (and bound)
// on one about 94% its size. Posed on the adults' as it is, every joint of
// the body sits a little out from where the mesh was made around it, and
// the limbs stretch and kink between them; so a teen's skeleton is the
// shared one scaled down to their body's bind pose.
SimSkeleton scaled_to_body(const SimSkeleton& skeleton, const std::vector<Part>& parts)
{
    const int root = skeleton.find("root_trans");
    if (root < 0) return skeleton;
    const SimSkeleton::Bone& r = skeleton.bones[static_cast<size_t>(root)];
    // The body's bind pose, or (a head on its own, as Create a Sim's
    // pictures have) any part's.
    std::vector<const Part*> order;
    for (const Part& p : parts) {
        if (p.category == "body" || p.category == "top" || p.category == "bottom") order.push_back(&p);
    }
    for (const Part& p : parts) order.push_back(&p);
    for (const Part* part : order) {
        const Part& p = *part;
        if (r.bone_id < 0 || static_cast<size_t>(r.bone_id) >= p.bind_poses.size()) continue;
        float bound[3], rest[3];
        SimTransform::from(p.bind_poses[static_cast<size_t>(r.bone_id)]).inverse().translation_column(bound);
        r.world.translation_column(rest);
        if (rest[2] < 0.1f) break;
        const float k = bound[2] / rest[2];
        if (k < 0.8f || k > 0.99f) break; // bound on the skeleton as it is
        SimSkeleton out = skeleton;
        out.scale = k;
        for (SimSkeleton::Bone& b : out.bones) {
            for (float& t : b.local.t) t *= k;
            b.world = b.parent >= 0 ? out.bones[static_cast<size_t>(b.parent)].world * SimTransform::from(b.local) : SimTransform::from(b.local);
        }
        return out;
    }
    return skeleton;
}

std::shared_ptr<const Model> assemble_sim(Build& build, const std::vector<Part>& parts, const SimSkeleton& shared_skeleton, int tone,
    int age_flag, const std::string& name, SimBuilder::Stats* stats, SimRig* rig, char gender = 0)
{
    const SimSkeleton skeleton = age_flag == 4 ? scaled_to_body(shared_skeleton, parts) : shared_skeleton;
    std::string prefix;
    for (const Part& p : parts) {
        if (p.category != "body" && p.category != "top" && p.category != "bottom") continue;
        const std::string n = lower(sg::strip_name_prefix(p.material->name));
        if (n.size() >= 2) prefix = n.substr(0, 2);
        break;
    }
    // The bare skin under the clothes is the age's (children and toddlers
    // have one for both genders: "cu", "pu") or the age's and gender's own.
    // The clothes' names don't always say which ("cf" clothes go over "cu"
    // skin), so the Sim's own age and gender come first.
    const char age_letter = age_flag == 1 ? 'p' : age_flag == 2 ? 'c' : age_flag == 4 ? 't' : age_flag == 8 ? 'a' : age_flag == 16 ? 'e' : 0;
    if (!gender && prefix.size() >= 2 && (prefix[1] == 'f' || prefix[1] == 'm')) gender = prefix[1];
    std::vector<std::string> bodies;
    if (age_letter && gender) bodies.push_back(std::string{age_letter, gender});
    if (age_letter) bodies.push_back(std::string{age_letter, 'u'}); // children and toddlers share one skin
    if (!prefix.empty()) bodies.push_back(prefix);
    const char a = age_letter ? age_letter : prefix.empty() ? 0 : prefix[0];
    if (a) bodies.push_back(std::string{a, 'f'}), bodies.push_back(std::string{a, 'm'});
    std::string skin_texture;
    for (const std::string& body : bodies) {
        if (auto c = build.named(std::format("{}bodynaked_nude_s{}", body, tone), type_ids::ScenegraphTxmt, false)) {
            if (const sg::Block* m = c->first(sg::block::Material)) {
                if (const std::string* t = m->property("stdMatBaseTextureName")) skin_texture = *t;
            }
        }
        if (!skin_texture.empty()) break;
    }

    // Pose: arms down from the bind pose (per bone id).
    std::unordered_map<int32_t, SimTransform> pose;
    for (const auto& [side, sign] : {std::pair{"r", 1.0f}, std::pair{"l", -1.0f}}) {
        const int upper = skeleton.find(std::format("{}_upperarm", side));
        const int fore = skeleton.find(std::format("{}_forearm", side));
        if (upper < 0) continue;
        float shoulder[3];
        skeleton.bones[static_cast<size_t>(upper)].world.translation_column(shoulder);
        const float y_axis[3] = {0, 1, 0}, x_axis[3] = {1, 0, 0};
        const SimTransform drop = SimTransform::rotation(y_axis, sign * kArmDrop * std::numbers::pi_v<float> / 180, shoulder);
        SimTransform lower_arm = drop;
        if (fore >= 0) {
            float elbow[3], at[3];
            skeleton.bones[static_cast<size_t>(fore)].world.translation_column(elbow);
            drop.point(elbow, at);
            lower_arm = SimTransform::rotation(x_axis, -kElbowBend * std::numbers::pi_v<float> / 180, at) * drop;
        }
        auto under = [&](int b, int ancestor) {
            for (; b >= 0; b = skeleton.bones[static_cast<size_t>(b)].parent) {
                if (b == ancestor) return true;
            }
            return false;
        };
        for (size_t b = 0; b < skeleton.bones.size(); ++b) {
            const int32_t id = skeleton.bones[b].bone_id;
            if (id < 0 || id > 1023 || !under(static_cast<int>(b), upper)) continue;
            pose[id] = fore >= 0 && under(static_cast<int>(b), fore) ? lower_arm : drop;
        }
    }

    if (rig) {
        rig->skeleton = skeleton;
        rig->meshes.clear();
        // Age flags: 1 toddler, 2 child, 4 teen, 8 adult, 16 elder, 32 baby.
        switch (age_flag) {
        case 1: rig->age = 'p'; break;
        case 2: rig->age = 'c'; break;
        case 4: rig->age = 't'; break;
        case 8: rig->age = 'a'; break;
        case 16: rig->age = 'e'; break;
        case 32: rig->age = 'b'; break;
        default: rig->age = prefix.empty() ? 'a' : prefix[0]; break;
        }
        rig->gender = gender ? gender : prefix.size() >= 2 && prefix[1] == 'f' ? 'f' : 'm';
    }

    // Meshes, skinned into the pose, with their textures layered.
    auto model = std::make_shared<Model>();
    model->name = name;
    std::map<std::string, std::shared_ptr<const ModelImage>> images;
    int missing_textures = 0;
    for (const Part& part : parts) {
        const sg::Block& mat = *part.material;
        std::vector<std::string> layers;
        if (const int n = parse_int(mat.property("numTexturesToComposite")).value_or(0); n > 0) {
            for (int i = 0; i < n && i < 16; ++i) {
                if (const std::string* t = mat.property(std::format("baseTexture{}", i)); t && !t->empty()) layers.push_back(*t);
            }
        }
        const std::string* base = mat.property("stdMatBaseTextureName");
        if (layers.empty() && base && !base->empty()) {
            if ((part.category == "body" || part.category == "top" || part.category == "bottom") && !skin_texture.empty()) layers.push_back(skin_texture);
            layers.push_back(*base);
        }
        // The face wears what's painted on it, over its skin.
        if (!build.paint.empty() && !layers.empty() && lower(part.name) == "face") {
            auto paint = build.paint;
            std::stable_sort(paint.begin(), paint.end(), [](const auto& x, const auto& y) { return x.first < y.first; });
            for (const auto& [layer, texture] : paint) layers.push_back(texture);
        }

        ModelMesh mesh;
        mesh.part = part.name;
        mesh.geometry = part.category;
        const std::string blend = lower(mat.property("stdMatAlphaBlendMode") ? *mat.property("stdMatAlphaBlendMode") : std::string{});
        const bool cutout = layers.size() == 1 &&
                            ((mat.property("stdMatAlphaTestEnabled") && parse_int(mat.property("stdMatAlphaTestEnabled")).value_or(0) != 0) ||
                                (!blend.empty() && blend != "none"));
        if (!layers.empty()) {
            std::string id;
            for (const auto& l : layers) id += lower(l) + "|";
            auto it = images.find(id);
            if (it == images.end()) {
                auto img = std::make_shared<ModelImage>();
                for (const std::string& l : layers) {
                    std::vector<uint8_t> rgba;
                    int w = 0, h = 0;
                    if (!build.texture(l, rgba, w, h) || w <= 0 || h <= 0) {
                        ++missing_textures;
                        continue;
                    }
                    if (img->rgba.empty()) {
                        img->width = w;
                        img->height = h;
                        img->rgba = std::move(rgba);
                    } else {
                        composite_over(img->rgba, img->width, img->height, rgba, w, h);
                    }
                }
                if (!img->rgba.empty() && !cutout) {
                    for (size_t i = 3; i < img->rgba.size(); i += 4) img->rgba[i] = 255;
                }
                it = images.emplace(id, img->rgba.empty() ? nullptr : std::shared_ptr<const ModelImage>(img)).first;
            }
            if (it->second) {
                mesh.material.image = it->second;
                mesh.material.texture = std::format("sim:{}:{}", model->name, id);
            }
        }
        if (cutout) {
            mesh.material.alpha_test = true;
            mesh.material.alpha_ref = 0.5f;
        }
        // Untextured blended parts (glasses' lenses) are their material's own
        // colour, as see-through as it says, not a solid grey.
        if (layers.empty() && blend == "blend") {
            mesh.material.blend = ModelMaterial::Blend::Alpha;
            if (const std::string* d = mat.property("stdMatDiffCoef")) {
                float c[3];
                if (std::sscanf(d->c_str(), "%f,%f,%f", &c[0], &c[1], &c[2]) == 3) {
                    for (int k = 0; k < 3; ++k) mesh.material.diffuse[k] = std::clamp(c[k], 0.0f, 1.0f);
                }
            }
            float alpha = 1;
            if (const std::string* a = mat.property("stdMatUntexturedDiffAlpha")) alpha = std::strtof(a->c_str(), nullptr);
            if (const std::string* m = mat.property("stdMatAlphaMultiplier")) alpha *= std::strtof(m->c_str(), nullptr);
            mesh.material.alpha_multiplier = std::clamp(alpha, 0.0f, 1.0f);
        }

        const sg::Primitive& p = part.primitive;
        const size_t n = p.positions.size() / 3;
        const bool skinned = p.bones.size() == n * 4 && p.weights.size() == n * 4 && !pose.empty();
        mesh.vertices.resize(n * 8);
        for (size_t i = 0; i < n; ++i) {
            float* v = &mesh.vertices[i * 8];
            const float* pos = &p.positions[i * 3];
            const float up[3] = {0, 0, 1};
            const float* nrm = p.normals.size() == n * 3 ? &p.normals[i * 3] : up;
            float sp[3] = {0, 0, 0}, sn[3] = {0, 0, 0}, total = 0;
            if (skinned) {
                for (int k = 0; k < 4; ++k) {
                    const int16_t b = p.bones[i * 4 + k];
                    const float w = p.weights[i * 4 + k];
                    if (b < 0 || w <= 0) continue;
                    float tp[3], tn[3];
                    if (auto it = pose.find(b); it != pose.end()) {
                        it->second.point(pos, tp);
                        it->second.vector(nrm, tn);
                    } else {
                        std::memcpy(tp, pos, sizeof tp);
                        std::memcpy(tn, nrm, sizeof tn);
                    }
                    for (int c = 0; c < 3; ++c) {
                        sp[c] += tp[c] * w;
                        sn[c] += tn[c] * w;
                    }
                    total += w;
                }
            }
            if (total > 0) {
                for (int c = 0; c < 3; ++c) v[c] = sp[c] / total;
            } else {
                std::memcpy(v, pos, 3 * sizeof(float));
                std::memcpy(sn, nrm, sizeof sn);
            }
            const float l = std::sqrt(sn[0] * sn[0] + sn[1] * sn[1] + sn[2] * sn[2]);
            for (int c = 0; c < 3; ++c) v[3 + c] = l > 0 ? sn[c] / l : (c == 2 ? 1.0f : 0.0f);
            if (p.uvs.size() == n * 2) {
                v[6] = p.uvs[i * 2];
                v[7] = p.uvs[i * 2 + 1];
            }
        }
        mesh.indices = p.indices;
        model->meshes.push_back(std::move(mesh));
        if (rig) {
            SimRig::Mesh& r = rig->meshes.emplace_back();
            if (p.bones.size() == n * 4 && p.weights.size() == n * 4) {
                r.positions = p.positions;
                r.normals = p.normals;
                r.bones = p.bones;
                r.weights = p.weights;
                for (const sg::Primitive::Morph& m : p.morphs) {
                    if (m.target < part.shape_names.size() && m.deltas.size() == p.positions.size()) r.shapes.push_back({part.shape_names[m.target], m.deltas});
                }
                // The geometry's own bind pose where it has one for a joint,
                // else the skeleton's rest pose. Some hair binds its hair
                // joints (which Sims' animations leave alone) turned another
                // way than the skeleton has them; bound like that the hair
                // would swing out from the head, so those joints are bound
                // as below and the hair stays as it was made.
                for (const SimSkeleton::Bone& bone : skeleton.bones) {
                    if (bone.bone_id < 0 || bone.bone_id > 1023) continue;
                    const size_t id = static_cast<size_t>(bone.bone_id);
                    if (id >= r.inverse_bind.size()) r.inverse_bind.resize(id + 1);
                    r.inverse_bind[id] = bone.world.inverse();
                    if (id >= part.bind_poses.size()) continue;
                    const SimTransform inverse = SimTransform::from(part.bind_poses[id]);
                    r.inverse_bind[id] = inverse;
                    const SimTransform bound = inverse.inverse();
                    float trace = 0;
                    for (int i = 0; i < 3; ++i) {
                        for (int k = 0; k < 3; ++k) trace += bone.world.m[k][i] * bound.m[k][i];
                    }
                    const bool turned = (trace - 1) * 0.5f < 0.94f; // more than ~20 degrees
                    if (!turned || bone.name.find("hair") == std::string::npos) continue;
                    // The hair takes the rest pose itself (a teen's, on the
                    // skeleton scaled to their size).
                    const SimTransform fixed = bone.world;
                    r.inverse_bind[id] = fixed.inverse();
                }
            }
        }
    }

    bool first = true;
    for (const auto& mesh : model->meshes) {
        for (size_t i = 0; i + 8 <= mesh.vertices.size(); i += 8) {
            for (int k = 0; k < 3; ++k) {
                const float v = mesh.vertices[i + k];
                model->bounds_min[k] = first ? v : std::min(model->bounds_min[k], v);
                model->bounds_max[k] = first ? v : std::max(model->bounds_max[k], v);
            }
            first = false;
        }
    }
    if (stats) {
        stats->parts = static_cast<int>(parts.size());
        stats->missing_parts = build.missing();
        stats->missing_textures = missing_textures;
        stats->skeleton = !skeleton.bones.empty();
    }
    return model;
}

// What an appearance's value names: a key of its own ("type:group:instance")
// or a place in its key list.
std::optional<ResourceKey> entry_key(const std::string* value, const std::vector<ResourceKey>& keys)
{
    if (!value) return std::nullopt;
    if (value->find(':') != std::string::npos) {
        ResourceKey k;
        uint32_t* f[3] = {&k.type, &k.group, &k.instance};
        size_t at = 0;
        for (int i = 0; i < 3; ++i) {
            const size_t colon = value->find(':', at);
            *f[i] = static_cast<uint32_t>(std::strtoul(value->substr(at, colon - at).c_str(), nullptr, 16));
            if (colon == std::string::npos) break;
            at = colon + 1;
        }
        return k;
    }
    const auto idx = parse_int(value);
    if (!idx || *idx < 0 || static_cast<size_t>(*idx) >= keys.size() || keys[static_cast<size_t>(*idx)].type == 0) return std::nullopt;
    return keys[static_cast<size_t>(*idx)];
}

constexpr uint32_t kClothes = 0x04 | 0x08 | 0x10; // a top, a whole body, a bottom

} // namespace

// ---------------------------------------------------------------- builder

uint32_t character_outfits(const std::filesystem::path& character_file)
{
    std::string error;
    auto package = DbpfPackage::open(character_file, error);
    if (!package) return 0;
    uint32_t outfits = 0;
    for (const DbpfEntry& en : package->entries()) {
        if (en.key.type != type_ids::SimAppearance) continue;
        const auto d = package->read(en, error);
        const auto appearance = d ? PropertySet::parse(*d, error) : std::nullopt;
        if (!appearance) break;
        const int lists = parse_int(appearance->get("listcnt")).value_or(0);
        for (int i = 0; i < lists && i < 256; ++i) {
            const uint32_t composite = parse_u32(appearance->get(std::format("lk{}", i)));
            if (composite & kClothes && parse_int(appearance->get(std::format("ls{}", i))).value_or(0) > 0) outfits |= composite >> 16;
        }
        break;
    }
    return outfits;
}

std::shared_ptr<const Model> SimBuilder::build(const std::filesystem::path& character_file, std::string& error, Stats* stats, SimRig* rig,
    uint32_t outfit, uint32_t uniform)
{
    auto package = DbpfPackage::open(character_file, error);
    if (!package) return nullptr;
    Build build(m_resources, m_library, &*package, m_low_keys);

    std::optional<PropertySet> appearance;
    ResourceKey appearance_key;
    for (const DbpfEntry& en : package->entries()) {
        if (en.key.type != type_ids::SimAppearance) continue;
        std::string e;
        if (auto d = package->read(en, e)) appearance = PropertySet::parse(*d, e);
        appearance_key = en.key;
        break;
    }
    if (!appearance) {
        error = "no appearance";
        return nullptr;
    }
    const std::vector<ResourceKey> keys = build.key_list(appearance_key);

    // Skeleton, for posing.
    SimSkeleton skeleton;
    if (const auto sk = entry_key(appearance->get("skeletonkeyidx"), keys)) {
        if (auto c = build.collection(*sk)) skeleton = SimSkeleton::from(*c);
    }

    const int age_flag = parse_int(appearance->get("age")).value_or(0);
    const int gender_flag = parse_int(appearance->get("gender")).value_or(0); // 1 female, 2 male

    // The outfit's entries (the everyday one's unless asked for another).
    const uint32_t wanted = outfit ? outfit : kEverydayOutfit;
    std::vector<Part> parts;
    const auto add_lists = [&](const PropertySet& from, const std::vector<ResourceKey>& from_keys, const auto& takes) {
        const int lists = parse_int(from.get("listcnt")).value_or(0);
        for (int i = 0; i < lists && i < 256; ++i) {
            const uint32_t composite = parse_u32(from.get(std::format("lk{}", i)));
            if (!takes(composite)) continue;
            std::string category = "other";
            for (const auto& [bit, name] : kCategories) {
                if (composite & bit) {
                    category = name;
                    break;
                }
            }
            const int count = parse_int(from.get(std::format("ls{}", i))).value_or(0);
            for (int j = 0; j < count && j < 16; ++j) {
                if (const auto k = entry_key(from.get(std::format("le{}_{}", i, j)), from_keys)) build.add_entry(category, *k, parts);
            }
        }
    };
    // A uniform: the set of its clothes made for the Sim's age and gender.
    bool dressed = false;
    if (uniform) {
        for (const ResourceKey& k : m_resources.keys_of_type(type_ids::SimAppearance)) {
            if (k.group != uniform || dressed) continue;
            std::string e;
            const auto d = m_resources.read(k, e);
            const auto clothes = d ? PropertySet::parse(*d, e) : std::nullopt;
            if (!clothes || !(parse_int(clothes->get("age")).value_or(0) & age_flag) || !(parse_int(clothes->get("gender")).value_or(0) & gender_flag)) continue;
            // (Most have only an everyday outfit; maternity clothes, one of each kind.)
            const std::vector<ResourceKey> clothes_keys = build.key_list(k);
            for (const uint32_t kind : {wanted, kEverydayOutfit}) {
                if (!dressed) add_lists(*clothes, clothes_keys, [&](uint32_t c) { return c >> 16 == kind && c & kClothes; });
                dressed = !parts.empty();
            }
        }
        if (!dressed) {
            error = "no uniform for its age and gender";
            return nullptr;
        }
    }
    add_lists(*appearance, keys, [&](uint32_t composite) {
        if (dressed) return composite >> 16 == kEverydayOutfit && !(composite & kClothes);
        // Naked: the hair stays the everyday one.
        const bool hair = (composite & 0xFFFF) == 0x01;
        return composite >> 16 == (wanted == kNakedOutfit && hair ? kEverydayOutfit : wanted);
    });
    if (parts.empty()) {
        error = "no outfit parts";
        return nullptr;
    }

    // Skin tone (1-5) and the body prefix ("am", "af", ...) for bare skin under clothes.
    int tone = 1;
    if (const std::string* s = appearance->get("skincolor"); s && s->size() >= 8) {
        tone = std::clamp(static_cast<int>(std::strtoul(s->substr(0, 8).c_str(), nullptr, 16)), 1, 5);
    }
    return assemble_sim(build, parts, skeleton, tone, age_flag, character_file.stem().string(), stats, rig,
        gender_flag == 1 ? 'f' : gender_flag == 2 ? 'm' : 0);
}

uint32_t age_flag(char age)
{
    switch (age) {
    case 'p': return 1;
    case 'c': return 2;
    case 't': return 4;
    case 'e': return 16;
    case 'b': return 32;
    default: return 8;
    }
}

char age_letter(uint32_t flag)
{
    if (flag & 8) return 'a';
    if (flag & 4) return 't';
    if (flag & 16) return 'e';
    if (flag & 2) return 'c';
    if (flag & 1) return 'p';
    if (flag & 32) return 'b';
    return 'a';
}

std::shared_ptr<const Model> SimBuilder::build(const SimLook& look, std::string& error, Stats* stats, SimRig* rig)
{
    Build build(m_resources, m_library, nullptr, m_low_keys);
    build.cache_textures(&m_textures);
    // Teens, adults and elders share the adult skeleton.
    const char* skeleton_name = look.age == 'c' ? "cuskel_cres" : look.age == 'p' ? "puskel_cres" : look.age == 'b' ? "buskel_cres" : "auskel_cres";
    SimSkeleton skeleton;
    if (auto c = build.named(skeleton_name, type_ids::ScenegraphCres, false)) skeleton = SimSkeleton::from(*c);
    std::vector<Part> parts;
    for (const SimLook::Part& p : look.parts) build.add_entry(p.category, p.key, parts);
    if (parts.empty()) {
        error = "no parts";
        return nullptr;
    }
    return assemble_sim(build, parts, skeleton, std::clamp(look.skin_tone, 1, 5), static_cast<int>(age_flag(look.age)),
        std::format("cas:{}{}", look.age, look.gender), stats, rig, look.gender);
}

} // namespace genie

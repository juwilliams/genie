#include "content/model.h"

#include "content/hash.h"
#include "content/scenegraph_texture.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <format>

namespace genie {

// Row-major 3x4 affine transform: rotation/scale in m[r][0..2], translation in m[r][3].
struct ModelLibrary::Affine {
    float m[3][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}};

    static Affine from(const sg::Transform& t)
    {
        const float x = t.q[0], y = t.q[1], z = t.q[2], w = t.q[3];
        const float n = std::sqrt(x * x + y * y + z * z + w * w);
        Affine a;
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

    Affine operator*(const Affine& b) const
    {
        Affine o;
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 4; ++c) {
                float s = c == 3 ? m[r][3] : 0.0f;
                for (int k = 0; k < 3; ++k) s += m[r][k] * b.m[k][c];
                o.m[r][c] = s;
            }
        }
        return o;
    }

    void point(const float* in, float* out) const
    {
        for (int r = 0; r < 3; ++r) out[r] = m[r][0] * in[0] + m[r][1] * in[1] + m[r][2] * in[2] + m[r][3];
    }
    void vector(const float* in, float* out) const
    {
        for (int r = 0; r < 3; ++r) out[r] = m[r][0] * in[0] + m[r][1] * in[1] + m[r][2] * in[2];
    }

    // Back to a translation and rotation (the rotation part is orthonormal).
    sg::Transform transform() const
    {
        sg::Transform t;
        for (int r = 0; r < 3; ++r) t.t[r] = m[r][3];
        const float trace = m[0][0] + m[1][1] + m[2][2];
        float* q = t.q;
        if (trace > 0) {
            const float s = std::sqrt(trace + 1.0f) * 2;
            q[3] = 0.25f * s;
            q[0] = (m[2][1] - m[1][2]) / s;
            q[1] = (m[0][2] - m[2][0]) / s;
            q[2] = (m[1][0] - m[0][1]) / s;
        } else if (m[0][0] > m[1][1] && m[0][0] > m[2][2]) {
            const float s = std::sqrt(1.0f + m[0][0] - m[1][1] - m[2][2]) * 2;
            q[3] = (m[2][1] - m[1][2]) / s;
            q[0] = 0.25f * s;
            q[1] = (m[0][1] + m[1][0]) / s;
            q[2] = (m[0][2] + m[2][0]) / s;
        } else if (m[1][1] > m[2][2]) {
            const float s = std::sqrt(1.0f + m[1][1] - m[0][0] - m[2][2]) * 2;
            q[3] = (m[0][2] - m[2][0]) / s;
            q[0] = (m[0][1] + m[1][0]) / s;
            q[1] = 0.25f * s;
            q[2] = (m[1][2] + m[2][1]) / s;
        } else {
            const float s = std::sqrt(1.0f + m[2][2] - m[0][0] - m[1][1]) * 2;
            q[3] = (m[1][0] - m[0][1]) / s;
            q[0] = (m[0][2] + m[2][0]) / s;
            q[1] = (m[1][2] + m[2][1]) / s;
            q[2] = 0.25f * s;
        }
        return t;
    }
};

namespace {

constexpr int kMaxDepth = 6;
constexpr float kImposterSize = 64.0f; // lot imposter roof atlas span, in world units

bool ends_with(const std::string& s, std::string_view suffix)
{
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::string lower(std::string s)
{
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// A sink's "objectCutout" data list entry: a list holding one item, named
// for the mask texture. Found in the raw resource, as the data list readers
// skip values: name, item count, then the item's type and name.
std::string cutout_mask(const std::vector<uint8_t>& cres)
{
    static constexpr std::string_view tag = "\x0C" "objectCutout";
    auto at = std::search(cres.begin(), cres.end(), tag.begin(), tag.end());
    if (at == cres.end()) return {};
    size_t i = static_cast<size_t>(at - cres.begin()) + tag.size();
    if (i + 6 > cres.size() || cres[i] != 1 || cres[i + 1] != 0 || cres[i + 2] != 0 || cres[i + 3] != 0) return {};
    const size_t length = cres[i + 5];
    if (length == 0 || length >= 0x80 || i + 6 + length > cres.size()) return {};
    return std::string(reinterpret_cast<const char*>(&cres[i + 6]), length);
}

bool truthy(const std::string* v)
{
    if (!v) return false;
    const std::string s = lower(*v);
    return s == "1" || s == "true" || s == "on" || s == "yes";
}

} // namespace

size_t Model::triangle_count() const
{
    size_t n = 0;
    for (const auto& m : meshes) n += m.indices.size() / 3;
    return n;
}

std::optional<std::vector<uint8_t>> ModelLibrary::read(const ResourceKey& key, std::string& error, const DbpfPackage* local) const
{
    if (key.group == sg::kLocalGroup) {
        const DbpfEntry* entry = local ? local->find(key) : nullptr;
        if (!entry) {
            error = std::format("{} not found in its package", key);
            return std::nullopt;
        }
        return local->read(*entry, error);
    }
    return m_resources.read(key, error);
}

std::optional<sg::Collection> ModelLibrary::read_collection(const ResourceKey& key, std::string& error) const
{
    auto data = read(key, error, m_local);
    if (!data) return std::nullopt;
    return sg::Collection::parse(*data, error);
}

std::shared_ptr<const Model> ModelLibrary::load(const std::string& cres_name, std::string& error)
{
    return load_with(nullptr, cres_name, group_ids::Scenegraph, error);
}

std::shared_ptr<const Model> ModelLibrary::load_local(const DbpfPackage& package, const std::string& cres_name, std::string& error)
{
    return load_with(&package, cres_name, sg::kLocalGroup, error);
}

std::shared_ptr<const Model> ModelLibrary::load_shape(const std::string& shpe_name, std::string& error)
{
    auto model = std::make_shared<Model>();
    model->name = shpe_name;
    if (!add_shape(*model, key_from_name(shpe_name, group_ids::Scenegraph, type_ids::ScenegraphShpe), Affine{}, error)) return nullptr;
    if (model->meshes.empty()) {
        error = std::format("{}: no drawable meshes", shpe_name);
        return nullptr;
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
    return model;
}

std::shared_ptr<const Model> ModelLibrary::load_with(const DbpfPackage* local, const std::string& cres_name, uint32_t group, std::string& error)
{
    const std::string id = lower(cres_name) + (local ? "@" + local->path().generic_string() : std::string{});
    if (auto it = m_models.find(id); it != m_models.end()) return it->second;
    if (auto it = m_errors.find(id); it != m_errors.end()) {
        error = it->second;
        return nullptr;
    }

    auto fail = [&](std::string e) -> std::shared_ptr<const Model> {
        m_errors[id] = e;
        error = std::move(e);
        return nullptr;
    };

    // Local-group lookups go to `local` for the duration of this load.
    struct LocalScope {
        const DbpfPackage*& slot;
        const DbpfPackage* saved;
        ~LocalScope() { slot = saved; }
    } scope{m_local, m_local};
    m_local = local;

    std::string e;
    const auto data = read(key_from_name(cres_name, group, type_ids::ScenegraphCres), e, m_local);
    auto c = data ? sg::Collection::parse(*data, e) : std::nullopt;
    if (!c) return fail(std::format("{}: {}", cres_name, e));

    auto model = std::make_shared<Model>();
    model->name = cres_name;
    model->cutout = cutout_mask(*data);
    for (const auto& b : c->blocks) {
        if (b.type == sg::block::DataListExtension && b.name == "EffectsList") {
            model->effects.insert(model->effects.end(), b.properties.begin(), b.properties.end());
        }
    }
    std::string shape_error;
    add_collection(*model, *c, group, Affine{}, 0, shape_error);
    if (!lower(cres_name).starts_with("lighting")) model->lights.clear();
    if (model->meshes.empty()) {
        return fail(std::format("{}: no drawable meshes{}", cres_name, shape_error.empty() ? "" : " (" + shape_error + ")"));
    }

    float* mn = model->bounds_min;
    float* mx = model->bounds_max;
    bool first = true;
    for (const auto& mesh : model->meshes) {
        for (size_t i = 0; i + 8 <= mesh.vertices.size(); i += 8) {
            for (int k = 0; k < 3; ++k) {
                const float v = mesh.vertices[i + k];
                mn[k] = first ? v : std::min(mn[k], v);
                mx[k] = first ? v : std::max(mx[k], v);
            }
            first = false;
        }
    }
    m_models[id] = model;
    return model;
}

bool ModelLibrary::add_collection(Model& model, const sg::Collection& c, uint32_t group, const Affine& parent, int depth, std::string& error)
{
    const sg::Block* root = c.first(sg::block::ResourceNode);
    if (!root) {
        error = "resource has no cResourceNode";
        return false;
    }
    add_tree(model, c, *root, group, parent, depth, error);
    return true;
}

void ModelLibrary::add_tree(Model& model, const sg::Collection& c, const sg::Block& node, uint32_t group, const Affine& parent, int depth, std::string& error,
    int joint)
{
    if (depth > kMaxDepth) return;
    for (const sg::Ref& ref : node.children) {
        if (ref.kind == sg::Ref::Kind::External) {
            const auto key = c.link(ref, group);
            if (key && key->type == type_ids::ScenegraphCres) {
                std::string e;
                if (auto sub = read_collection(*key, e)) add_collection(model, *sub, key->group, parent, depth + 1, error);
            }
            continue;
        }
        if (ref.kind != sg::Ref::Kind::Internal || ref.index < 0 || static_cast<size_t>(ref.index) >= c.blocks.size()) continue;
        const sg::Block& child = c.blocks[static_cast<size_t>(ref.index)];
        if (&child == &node) continue;

        const Affine m = child.has_transform ? parent * Affine::from(child.transform) : parent;
        switch (child.type) {
        case sg::block::ShapeRefNode: {
            // A shape node can be a joint too (a door's leaf hung on one).
            const int own = child.bone_id >= 0 && child.bone_id < 1024 ? child.bone_id : joint;
            // Named, it's a place animations can key from too (a hand on
            // the espresso machine's steamer lever).
            if (!child.name.empty()) {
                model.nodes.try_emplace(lower(child.name), m.transform());
                model.node_hashes.try_emplace(crc32_mpeg2(child.name), lower(child.name));
            }
            for (const sg::Ref& shape : child.shapes) {
                if (const auto key = c.link(shape, group); key && key->type == type_ids::ScenegraphShpe) {
                    std::string e;
                    if (!add_shape(model, *key, m, e, own) && error.empty()) error = e;
                }
            }
            add_tree(model, c, child, group, m, depth + 1, error, own);
            break;
        }
        case sg::block::TransformNode:
            if (!child.name.empty()) {
                model.nodes.emplace(lower(child.name), m.transform());
                model.node_hashes.emplace(crc32_mpeg2(child.name), lower(child.name));
            }
            // Shapes under a joint move with it (a door's leaf under its hinge).
            add_tree(model, c, child, group, m, depth + 1, error, child.bone_id >= 0 && child.bone_id < 1024 ? child.bone_id : joint);
            break;
        case sg::block::LightRefNode:
            if (const auto light = c.link(child.location, group); light && (light->type == type_ids::ScenegraphPointLight || light->type == type_ids::ScenegraphSpotLight)) {
                const sg::Transform at = m.transform();
                model.lights.push_back({at.t[0], at.t[1], at.t[2]});
            }
            add_tree(model, c, child, group, m, depth + 1, error, joint);
            break;
        case sg::block::ViewerRefNodeRecursive:
        case sg::block::ResourceNode:
            add_tree(model, c, child, group, m, depth + 1, error, joint);
            break;
        default:
            break;
        }
    }
}

bool ModelLibrary::add_shape(Model& model, const ResourceKey& shape_key, const Affine& m, std::string& error, int joint)
{
    auto shape_c = read_collection(shape_key, error);
    if (!shape_c) return false;
    const sg::Block* shape = shape_c->first(sg::block::Shape);
    if (!shape) {
        error = "SHPE has no cShape block";
        return false;
    }
    const uint32_t group = shape_key.group;

    // Highest detail level available (lowest LOD value).
    uint32_t best_lod = UINT32_MAX;
    for (const auto& [lod, name] : shape->meshes) best_lod = std::min(best_lod, lod);

    bool any = false;
    for (const auto& [lod, mesh_name] : shape->meshes) {
        if (lod != best_lod) continue;
        std::string name = sg::strip_name_prefix(mesh_name);
        std::string e;
        auto gmnd = read_collection(key_from_name(name, group, type_ids::ScenegraphGmnd), e);
        if (!gmnd && !ends_with(lower(name), "_gmnd")) gmnd = read_collection(key_from_name(name + "_gmnd", group, type_ids::ScenegraphGmnd), e);
        if (!gmnd) {
            error = std::format("geometry node {}: {}", name, e);
            continue;
        }
        const sg::Block* node = gmnd->first(sg::block::GeometryNode);
        const auto gmdc_key = node ? gmnd->link(node->geometry, group) : std::nullopt;
        if (!gmdc_key) {
            error = std::format("geometry node {} has no geometry link", name);
            continue;
        }
        auto gmdc = read_collection(*gmdc_key, e);
        const sg::Block* data = gmdc ? gmdc->first(sg::block::GeometryData) : nullptr;
        if (!data) {
            error = std::format("geometry for {}: {}", name, e.empty() ? "missing data block" : e);
            continue;
        }

        // A mirror's reflection camera is bounded by a box: a helper, not drawn.
        if (lower(name).find("boundingbox") != std::string::npos) continue;

        for (const sg::Primitive& p : data->primitives) {
            const std::string* material_name = nullptr;
            for (const auto& [prim, mat] : shape->bindings) {
                if (lower(prim) == lower(p.name)) {
                    material_name = &mat;
                    break;
                }
            }
            if (!material_name) continue; // unbound primitives (shadows, bounds) are not drawn

            ModelMesh mesh;
            mesh.part = p.name;
            mesh.geometry = name;
            mesh.material = material(*material_name, group);
            if (!mesh.material.visible) continue;
            const size_t vcount = p.positions.size() / 3;
            mesh.vertices.resize(vcount * 8);
            for (size_t i = 0; i < vcount; ++i) {
                float* v = &mesh.vertices[i * 8];
                m.point(&p.positions[i * 3], v);
                if (!p.normals.empty()) {
                    float n[3];
                    m.vector(&p.normals[i * 3], n);
                    const float l = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
                    for (int k = 0; k < 3; ++k) v[3 + k] = l > 0 ? n[k] / l : 0.0f;
                } else {
                    v[5] = 1.0f;
                }
                if (mesh.material.position_uv) {
                    // Roof atlas covers the largest lot (64 cells) in model space.
                    v[6] = p.positions[i * 3] / kImposterSize;
                    v[7] = -p.positions[i * 3 + 1] / kImposterSize;
                } else if (mesh.material.vertex_alpha) {
                    // Without vertex colours, a faint shadow.
                    v[6] = p.alphas.empty() ? 0.3f : p.alphas[i];
                    v[7] = 0;
                } else if (!p.uvs.empty()) {
                    v[6] = p.uvs[i * 2];
                    v[7] = p.uvs[i * 2 + 1];
                }
            }
            mesh.indices = p.indices;
            for (const sg::Primitive::Morph& pm : p.morphs) {
                if (pm.target >= data->morph_names.size() || data->morph_names[pm.target].second.empty()) continue;
                ModelMesh::Morph morph;
                morph.name = data->morph_names[pm.target].second;
                morph.deltas.resize(vcount * 3);
                for (size_t i = 0; i < vcount && (i + 1) * 3 <= pm.deltas.size(); ++i) m.vector(&pm.deltas[i * 3], &morph.deltas[i * 3]);
                mesh.morphs.push_back(std::move(morph));
            }
            if (p.rigid_joint >= 0) {
                mesh.joints.assign(1, p.rigid_joint);
            } else if (joint >= 0 && p.bones.empty()) {
                mesh.joints.assign(1, static_cast<int16_t>(joint));
            } else if (p.bones.size() == vcount * 4 && p.weights.size() == vcount * 4 && vcount > 0) {
                // Each vertex's heaviest joint: objects move their parts rigidly.
                mesh.joints.resize(vcount);
                bool same = true;
                for (size_t i = 0; i < vcount; ++i) {
                    int16_t best = -1;
                    float best_w = -1;
                    for (int k = 0; k < 4; ++k) {
                        if (p.bones[i * 4 + k] >= 0 && p.weights[i * 4 + k] > best_w) {
                            best = p.bones[i * 4 + k];
                            best_w = p.weights[i * 4 + k];
                        }
                    }
                    mesh.joints[i] = best;
                    same = same && best == mesh.joints[0];
                }
                if (same) mesh.joints.resize(1);
            }
            model.meshes.push_back(std::move(mesh));
            any = true;
        }
    }
    return any;
}

ModelMaterial material_from_definition(const sg::Block& block, const std::string& name)
{
    ModelMaterial out;
    const sg::Block* b = &block;
    const std::string stripped = name;
    if (const std::string* tex = b->property("stdMatBaseTextureName"); tex && !tex->empty()) {
        out.texture = sg::strip_name_prefix(*tex);
        if (!ends_with(lower(out.texture), "_txtr")) out.texture += "_txtr";
    } else if (!b->property("stdMatBaseTextureName")) {
        // Only fall back to the block's texture list when it holds a base
        // texture: glass lists just its reflection cube map, which is not
        // a picture to paint on the surface.
        const std::string* cube = b->property("stdMatEnvCubeTextureName");
        for (const std::string& t : b->textures) {
            const std::string n = lower(sg::strip_name_prefix(t));
            if (n.find("envcube") != std::string::npos || (cube && n.starts_with(lower(sg::strip_name_prefix(*cube))))) continue;
            out.texture = sg::strip_name_prefix(t);
            if (!ends_with(lower(out.texture), "_txtr")) out.texture += "_txtr";
            break;
        }
    }
    out.alpha_test = truthy(b->property("stdMatAlphaTestEnabled"));
    if (const std::string* ref = b->property("stdMatAlphaRefValue")) {
        char* end = nullptr;
        const float v = std::strtof(ref->c_str(), &end);
        if (end != ref->c_str()) out.alpha_ref = std::clamp(v > 1.0f ? v / 255.0f : v, 0.0f, 1.0f);
    }
    if (const std::string* blend = b->property("stdMatAlphaBlendMode")) {
        const std::string mode = lower(*blend);
        if (mode == "blend") out.blend = ModelMaterial::Blend::Alpha;
        else if (mode.find("add") != std::string::npos) out.blend = ModelMaterial::Blend::Additive;
    }
    // Nearly every material asks for its back faces to go; the few that show
    // both sides (leaves, some cloth) say "none". Drawn from behind too, a
    // taxi's grey ceiling came through its roof in patches.
    if (const std::string* cull = b->property("stdMatCullMode")) out.cull_back_faces = lower(*cull) == "cullclockwise";
    const std::string type = lower(b->material_type);
    // Types named for alpha ("PhongTextureAlpha", "TextureAlpha", ...) are
    // alpha blended when no blend mode says otherwise. Vertex alpha is below.
    const bool has_mode = b->property("stdMatAlphaBlendMode") != nullptr;
    const bool implied_alpha = !has_mode && type.find("alpha") != std::string::npos && type != "vertexalpha" &&
                               type != "additivetexturealphablend";
    out.visible = type != "null";
    // Lot imposter materials name their texture by convention instead of
    // by property: pre-lit atlases stored next to the imposter model. They are
    // drawn as the game's imposters.matShad draws them: the textures are
    // renders of the lot with pre-multiplied alpha and no mipmaps.
    const std::string* page = b->property("page");
    if (type == "imposterwallmaterial" || type == "imposterdualpackedslicematerial") {
        const bool wall = type == "imposterwallmaterial";
        out.texture = std::format("{}_{}_txtr", wall ? "walls" : "slices", page ? *page : "0");
        // Walls keep texels above 64/255 and slices above 127/255, then blend
        // what is kept so window glass and edges stay soft.
        out.alpha_test = true;
        out.alpha_ref = wall ? 64.0f / 255.0f : 127.0f / 255.0f;
        out.blend = ModelMaterial::Blend::Premultiplied;
        out.blend_with_opaque = true;
        out.filter = ModelMaterial::Filter::Point;
        out.lighting = false;
        out.cull_back_faces = true;
    } else if (type == "imposterroofmaterial") {
        out.texture = "roofs_txtr";
        out.position_uv = true;
        out.lighting = false;
        out.filter = ModelMaterial::Filter::Bilinear;
        out.clamp_uv = true;
        // Roof imposters are single-sided and drawn from both sides.
    } else if (type == "imposterterrainmaterial") {
        out.texture = "terrain_txtr";
        out.lighting = false;
        out.depth_bias = 1;
        out.blend = ModelMaterial::Blend::Premultiplied; // transparent where the lot keeps the neighborhood ground
        out.filter = ModelMaterial::Filter::Bilinear;
        out.clamp_uv = true;
    }
    if (const std::string* lit = b->property("stdMatLightingEnabled")) out.lighting = truthy(lit);
    if (const std::string* diff = b->property("stdMatDiffCoef")) {
        float rgb[4] = {1, 1, 1, 1};
        const char* p = diff->c_str();
        int read = 0;
        for (; read < 4; ++read) {
            char* end = nullptr;
            rgb[read] = std::strtof(p, &end);
            if (end == p) break;
            p = *end == ',' ? end + 1 : end;
        }
        // Some materials keep their diffuse divided down, with the factor to
        // undo it beside it (0.47 with 2.1 is about 1).
        float scale = 1;
        if (const std::string* inv = b->property("deprecatedStdMatInvDiffuseCoeffMultiplier")) {
            char* end = nullptr;
            const float v = std::strtof(inv->c_str(), &end);
            if (end != inv->c_str() && v > 0) scale = v;
        }
        if (read >= 3) {
            for (int i = 0; i < 3; ++i) out.diffuse[i] = std::clamp(rgb[i] * scale, 0.0f, 1.0f);
        }
        // Older material types named for alpha (PhongAlpha glass and the
        // like) are see-through by their diffuse alpha.
        if (read == 4 && implied_alpha) out.alpha_multiplier = std::clamp(rgb[3], 0.0f, 1.0f);
    }
    // Older material types name no blend mode; their type says how they draw.
    if (implied_alpha) out.blend = ModelMaterial::Blend::Alpha;
    if (!has_mode && type == "additivetextureblend") out.blend = ModelMaterial::Blend::Additive;
    // Animated water (bath and sink water) is see-through.
    if (type.starts_with("water") && out.blend == ModelMaterial::Blend::None) out.blend = ModelMaterial::Blend::Alpha;
    // "TextureAlpha" materials (ground shadows under some objects) are unlit.
    if (type == "texturealpha" && !b->property("stdMatLightingEnabled")) out.lighting = false;
    // "VertexAlpha" materials (ground and wall shadows under counters and the
    // like) fade by the geometry's vertex alpha, whatever their blend mode says.
    if (type == "vertexalpha") {
        out.blend = ModelMaterial::Blend::Alpha;
        out.vertex_alpha = out.texture.empty();
    }
    // Untextured blended surfaces (window glass) take their see-through
    // amount from the untextured diffuse alpha.
    if (out.blend == ModelMaterial::Blend::Alpha && out.texture.empty()) {
        const std::string* untextured = b->property("stdMatUntexturedDiffAlpha");
        if (untextured) {
            char* end = nullptr;
            const float v = std::strtof(untextured->c_str(), &end);
            if (end != untextured->c_str()) out.alpha_multiplier = std::clamp(v, 0.0f, 1.0f);
        }
    }
    if (const std::string* mul = b->property("stdMatAlphaMultiplier")) {
        char* end = nullptr;
        const float v = std::strtof(mul->c_str(), &end);
        if (end != mul->c_str()) out.alpha_multiplier *= std::clamp(v, 0.0f, 1.0f);
    }
    // Light glows and light cones are additive night effects that the game
    // only shows while a light is on.
    const std::string lname = lower(stripped);
    const bool glow_name = lname.find("glow") != std::string::npos || lname.find("_lit") != std::string::npos ||
                           lname.find("volumelight") != std::string::npos;
    if (type == "additivetexturealphablend" || (out.blend == ModelMaterial::Blend::Additive && glow_name))
        out.night_only = true;
    return out;
}

ModelMaterial ModelLibrary::material(const std::string& name, uint32_t group)
{
    const std::string id = lower(name) + (group == sg::kLocalGroup && m_local ? "@" + m_local->path().generic_string() : std::string{});
    if (auto it = m_materials.find(id); it != m_materials.end()) return it->second;

    ModelMaterial out;
    std::string stripped = sg::strip_name_prefix(name);
    if (!ends_with(lower(stripped), "_txmt")) stripped += "_txmt";
    std::string e;
    auto c = read_collection(key_from_name(stripped, group, type_ids::ScenegraphTxmt), e);
    if (!c && group != group_ids::Scenegraph) c = read_collection(key_from_name(stripped, group_ids::Scenegraph, type_ids::ScenegraphTxmt), e);
    if (group == sg::kLocalGroup) out.local = m_local;
    if (const sg::Block* b = c ? c->first(sg::block::Material) : nullptr) {
        const DbpfPackage* local = out.local;
        out = material_from_definition(*b, stripped);
        out.local = local;
    }
    m_materials[id] = out;
    return out;
}

std::optional<ModelMaterial> ModelLibrary::shared_material(const std::string& name)
{
    std::string stripped = sg::strip_name_prefix(name);
    if (const std::string live = lower(stripped); m_live_materials.contains(live)) {
        ModelMaterial out;
        out.texture = std::string(kLivePicture) + live;
        out.lighting = false;
        out.filter = ModelMaterial::Filter::Bilinear;
        out.clamp_uv = true;
        return out;
    }
    if (!ends_with(lower(stripped), "_txmt")) stripped += "_txmt";
    if (!m_resources.find(key_from_name(stripped, group_ids::Scenegraph, type_ids::ScenegraphTxmt))) return std::nullopt;
    // (For surfaces built here, walls and floors and their edges, whose
    // triangles aren't wound the game's way: both sides show.)
    ModelMaterial out = material(stripped, group_ids::Scenegraph);
    out.cull_back_faces = false;
    return out;
}

bool ModelLibrary::load_texture(const std::string& txtr_name, std::vector<uint8_t>& rgba, int& w, int& h, std::string& error,
    const DbpfPackage* local) const
{
    if (txtr_name.starts_with(kLivePicture)) {
        w = h = 4;
        rgba.assign(4 * 4 * 4, 0);
        for (size_t i = 3; i < rgba.size(); i += 4) rgba[i] = 255;
        return true;
    }
    std::optional<std::vector<uint8_t>> data;
    if (local) data = read(key_from_name(txtr_name, sg::kLocalGroup, type_ids::ScenegraphTexture), error, local);
    if (!data) data = m_resources.read(key_from_name(txtr_name, group_ids::Scenegraph, type_ids::ScenegraphTexture), error);
    if (!data) return false;
    auto tex = ScenegraphTexture::parse(*data, error);
    if (!tex) return false;
    const auto resolver = [this, local](const std::string& lifo) -> std::optional<std::vector<uint8_t>> {
        std::string e;
        if (local) {
            if (auto d = read(key_from_name(lifo, sg::kLocalGroup, type_ids::ScenegraphLifo), e, local)) return d;
        }
        return m_resources.read(key_from_name(lifo, group_ids::Scenegraph, type_ids::ScenegraphLifo), e);
    };
    return tex->decode_largest(rgba, w, h, error, resolver);
}

} // namespace genie

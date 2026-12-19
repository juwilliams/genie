// genie-pkg: inspect DBPF packages from a Sims 2 install.
//
//   genie-pkg list <file.package>            list every resource
//   genie-pkg verify <file-or-folder>         parse and decompress everything, report failures
//   genie-pkg types <file-or-folder>          resource counts per type
//   genie-pkg strings <file.package>          summarize STR# tables (counts only)
//   genie-pkg images <file.package>           decode raw image resources, report formats
//   genie-pkg scenegraph <file-or-folder>     parse CRES/SHPE/GMND/GMDC/TXMT resources, report failures
//   genie-pkg hood <game-dir> <N001>          load a neighborhood's decorations and their models
//   genie-pkg install <game-dir> [pack-dir...] find the base game and its packs, index them in
//                                             load order and report what each pack replaces

#include "content/dbpf.h"
#include "content/game_install.h"
#include "content/image.h"
#include "content/lot.h"
#include "content/lot_architecture.h"
#include "content/lot_roof.h"
#include "content/model.h"
#include "content/neighborhood_decorations.h"
#include "content/scenegraph.h"
#include "content/resource_index.h"
#include "content/string_table.h"

#include <chrono>
#include <cstdio>
#include <format>
#include <algorithm>
#include <map>
#include <memory>
#include <string>
#include <vector>

using namespace genie;

namespace {
template <typename... Args>
void println(std::format_string<Args...> fmt, Args&&... args) { std::puts(std::format(fmt, std::forward<Args>(args)...).c_str()); }
template <typename... Args>
void println(FILE* f, std::format_string<Args...> fmt, Args&&... args) { std::fputs((std::format(fmt, std::forward<Args>(args)...) + "\n").c_str(), f); }
} // namespace

namespace {

int usage()
{
    println(stderr, "usage: genie-pkg <list|verify|types|strings|images|scenegraph> <path>\n       genie-pkg hood <game-dir> <N001>\n       genie-pkg install <game-dir> [pack-dir...]");
    return 2;
}

std::vector<std::unique_ptr<DbpfPackage>> load(const std::filesystem::path& p, std::vector<std::string>& failures)
{
    std::vector<std::unique_ptr<DbpfPackage>> out;
    std::vector<std::filesystem::path> files;
    if (std::filesystem::is_directory(p)) {
        for (auto& e : std::filesystem::recursive_directory_iterator(p)) {
            if (e.is_regular_file() && e.path().extension() == ".package") files.push_back(e.path());
        }
        std::sort(files.begin(), files.end());
    } else {
        files.push_back(p);
    }
    for (auto& f : files) {
        std::string err;
        auto pkg = DbpfPackage::open(f, err);
        if (pkg) out.push_back(std::make_unique<DbpfPackage>(std::move(*pkg)));
        else failures.push_back(err);
    }
    return out;
}

int hood(const std::filesystem::path& game, const std::string& prefix)
{
    const auto t0 = std::chrono::steady_clock::now();
    ResourceIndex index;
    std::vector<std::string> failures;
    index.add_directory(game / "TSData" / "Res", failures);
    const auto pkg_path = game / "TSData" / "Res" / "UserData" / "Neighborhoods" / prefix / (prefix + "_Neighborhood.package");
    std::string err;
    auto pkg = DbpfPackage::open(pkg_path, err);
    if (!pkg) {
        println(stderr, "{}", err);
        return 1;
    }
    std::optional<NeighborhoodDecorations> deco;
    for (auto& e : pkg->entries()) {
        if (e.key.type != type_ids::NeighborhoodDecorations) continue;
        auto data = pkg->read(e, err);
        if (data) deco = NeighborhoodDecorations::parse(*data, err);
    }
    if (!deco) {
        println(stderr, "decorations: {}", err);
        return 1;
    }
    size_t object_failures = 0;
    const auto objects = load_neighborhood_objects(index, &object_failures);
    println("{}: decorations v{}: {} flora, {} roads, {} bridges, {} props; {} neighborhood objects known ({} unreadable)",
        prefix, deco->version, deco->flora.size(), deco->roads.size(), deco->bridges.size(), deco->props.size(), objects.size(), object_failures);

    ModelLibrary models(index);
    std::map<std::string, std::string> model_failures;
    size_t placed = 0, unknown_guid = 0;
    std::map<std::string, size_t> loaded;
    auto place = [&](const std::string& name) {
        std::string e;
        auto m = models.load(name, e);
        if (m) {
            ++placed;
            loaded[name] = m->triangle_count();
        } else {
            model_failures[name] = e;
        }
    };
    for (const auto* list : {&deco->flora, &deco->props}) {
        for (const auto& o : *list) {
            auto it = objects.find(o.guid);
            if (it == objects.end()) {
                ++unknown_guid;
                continue;
            }
            place(it->second);
        }
    }
    for (const auto& b : deco->bridges) place(b.model_name());
    size_t textures = 0, texture_failures = 0;
    std::map<std::string, bool> seen;
    for (const auto& [name, tris] : loaded) {
        std::string e;
        auto m = models.load(name, e);
        for (const auto& mesh : m->meshes) {
            if (mesh.material.texture.empty() || seen.contains(mesh.material.texture)) continue;
            std::vector<uint8_t> rgba;
            int w = 0, h = 0;
            const bool ok = models.load_texture(mesh.material.texture, rgba, w, h, e);
            seen[mesh.material.texture] = ok;
            ok ? ++textures : ++texture_failures;
        }
    }
    // Lot buildings ("imposter" models stored in each lot's package).
    size_t lots = 0, lot_models = 0, lot_tris = 0;
    // Floors in the lot view: catalog entries resolve floor coverings to materials.
    size_t catalog_failures = 0;
    const auto catalog_materials = load_catalog_materials(index, catalog_failures);
    const auto catalog = [&](uint32_t guid) -> const std::string* {
        auto it = catalog_materials.find(guid);
        return it == catalog_materials.end() ? nullptr : &it->second;
    };
    size_t floor_lots = 0, floor_tris = 0, floor_materials = 0, floor_missing = 0;
    size_t roof_styles_failed = 0;
    const auto roof_styles = load_roof_styles(index, roof_styles_failed);
    size_t roof_count = 0, roof_built = 0, roof_tris = 0, roof_unknown_style = 0;
    size_t wall_lots = 0, wall_tris = 0, wall_segments = 0, wall_materials = 0, wall_missing = 0;
    std::vector<std::unique_ptr<DbpfPackage>> lot_packages;
    for (auto& e : pkg->entries()) {
        if (e.key.type != type_ids::LotInfo) continue;
        ++lots;
        auto data = pkg->read(e, err);
        auto lot = data ? LotInfo::parse(*data, err) : std::nullopt;
        if (!lot) {
            model_failures[std::format("lot info {}", lots)] = err;
            continue;
        }
        const auto lot_path = pkg_path.parent_path() / "Lots" / std::format("{}_Lot{}.package", prefix, lot->lot_id);
        auto lot_pkg = DbpfPackage::open(lot_path, err);
        if (!lot_pkg) {
            model_failures[std::format("lot {}", lot->lot_id)] = err;
            continue;
        }
        lot_packages.push_back(std::make_unique<DbpfPackage>(std::move(*lot_pkg)));
        if (auto arch = LotArchitecture::load(*lot_packages.back(), err)) {
            ++floor_lots;
            for (const auto& g : build_floors(*arch, [&](const std::string& v) { return floor_material_name(v, catalog); })) {
                ++floor_materials;
                floor_tris += g.indices.size() / 3;
                const bool generated = g.material == kFloorEdgeMaterial || g.material == kFloorFallbackMaterial;
                if (!generated && !models.shared_material(g.material)) ++floor_missing;
            }
            const RoofCollection roofs(arch->roofs, arch->elevation, arch->base_floor);
            roof_count += arch->roofs.size();
            roof_built += roofs.size();
            if (roofs.size() > 0) {
                LotMesh top, edges, trim, under;
                roofs.build(top, edges, trim, under);
                roof_tris += (top.indices.size() + edges.indices.size() + trim.indices.size() + under.indices.size()) / 3;
                if (!roof_styles.contains(roofs.style())) ++roof_unknown_style;
            }
            if (!arch->walls_error.empty()) {
                model_failures[std::format("lot {} walls", lot->lot_id)] = std::format("lot {} walls: {}", lot->lot_id, arch->walls_error);
            } else {
                ++wall_lots;
                wall_segments += arch->wall_graph.lines.size();
                for (const auto& g : build_walls(*arch, [&](const std::string& v) { return wall_material_name(v, catalog); })) {
                    ++wall_materials;
                    wall_tris += g.indices.size() / 3;
                    if (!models.shared_material(g.material)) ++wall_missing;
                }
            }
        } else {
            model_failures[std::format("lot {} floors", lot->lot_id)] = std::format("lot {} floors: {}", lot->lot_id, err);
        }
        auto m = models.load_local(*lot_packages.back(), "imposter_cres", err);
        if (!m) {
            model_failures[std::format("lot {}", lot->lot_id)] = std::format("lot {}: {}", lot->lot_id, err);
            continue;
        }
        ++lot_models;
        lot_tris += m->triangle_count();
        for (const auto& mesh : m->meshes) {
            if (mesh.material.texture.empty()) continue;
            std::vector<uint8_t> rgba;
            int w = 0, h = 0;
            std::string e2;
            models.load_texture(mesh.material.texture, rgba, w, h, e2, mesh.material.local) ? ++textures : ++texture_failures;
        }
    }
    println("{} lots, {} lot buildings loaded ({} triangles)", lots, lot_models, lot_tris);
    println("{} catalog materials ({} unreadable); floors on {} lots: {} triangles in {} lot materials, {} materials missing",
        catalog_materials.size(), catalog_failures, floor_lots, floor_tris, floor_materials, floor_missing);
    println("{} roof styles ({} unreadable); {} roofs, {} built ({} triangles); {} lots with an unknown roof style", roof_styles.size(),
        roof_styles_failed, roof_count, roof_built, roof_tris, roof_unknown_style);
    println("walls on {} lots: {} segments, {} triangles in {} lot materials, {} materials missing", wall_lots, wall_segments, wall_tris,
        wall_materials, wall_missing);

    size_t tris = 0;
    for (auto& [n, t] : loaded) tris += t;
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    println("{} decorations placed from {} models ({} triangles total); {} unknown guids; {} models failed", placed, loaded.size(), tris, unknown_guid, model_failures.size());
    println("{} textures decoded, {} failed; {} ms", textures, texture_failures, ms);
    for (auto& [n, e] : model_failures) println("  failed: {}", e);
    return model_failures.empty() ? 0 : 1;
}

// Finds the installed products, indexes them as the engine does, and reports
// per product how many resources it adds and how many earlier ones it replaces,
// by resource type.
int install(const std::filesystem::path& game_dir, std::vector<std::filesystem::path> extra)
{
    std::vector<std::string> warnings;
    const auto gi = GameInstall::discover(game_dir, GameInstall::Options{std::move(extra), true}, warnings);
    for (const auto& w : warnings) println("warning: {}", w);
    println("{} product(s) found", gi.products().size());
    ResourceIndex index;
    for (const auto& ip : gi.products()) {
        const auto& info = product_info(ip.product);
        const auto layer = static_cast<uint8_t>(ip.product);
        std::vector<std::filesystem::path> files;
        std::error_code ec;
        for (auto it = std::filesystem::recursive_directory_iterator(ip.res(), ec); !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
            if (it->is_regular_file() && it->path().extension() == ".package") files.push_back(it->path());
        }
        std::sort(files.begin(), files.end());
        size_t added = 0, replaced = 0, failed = 0;
        std::map<uint32_t, size_t> replaced_by_type;
        for (const auto& f : files) {
            std::string err;
            auto pkg = DbpfPackage::open(f, err);
            if (!pkg) { ++failed; println("  failed: {}", err); continue; }
            for (const auto& e : pkg->entries()) {
                if (e.key.type == type_ids::Directory) continue;
                auto prev = index.find(e.key);
                if (prev && prev->layer < layer) { ++replaced; ++replaced_by_type[e.key.type]; }
                else if (!prev) ++added;
            }
            index.add_package(std::move(*pkg), layer);
        }
        println("{:<4} {:<38} {:>5} packages ({} failed), {:>7} new keys, {:>6} replaced  {}", info.code, info.name,
            files.size(), failed, added, replaced, ip.root.string());
        for (const auto& [type, n] : replaced_by_type) println("       replaces {:>6} of type 0x{:08X}", n, type);
    }
    const auto st = index.stats();
    println("total: {} packages, {} resources, {} unique keys, {} replaced by a later pack", st.packages, st.resources, st.unique_keys, st.overridden);
    return gi.products().empty() ? 1 : 0;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 3) return usage();
    const std::string cmd = argv[1];
    const std::filesystem::path path = argv[2];

    std::vector<std::string> failures;
    const auto t0 = std::chrono::steady_clock::now();
    if (cmd == "hood") return argc < 4 ? usage() : hood(path, argv[3]);
    if (cmd == "install") return install(path, std::vector<std::filesystem::path>(argv + 3, argv + argc));
    auto pkgs = load(path, failures);

    if (cmd == "list") {
        for (auto& p : pkgs) {
            println("{} (DBPF {}.{}, index minor {}, {} entries)", p->path().string(), p->major_version(), p->minor_version(), p->index_minor_version(), p->entries().size());
            for (auto& e : p->entries()) {
                println("  {}  {:>9} bytes{}", e.key, e.stored_size, e.compressed ? std::format("  (compressed, {} raw)", e.uncompressed_size) : "");
            }
        }
    } else if (cmd == "verify") {
        size_t resources = 0, compressed = 0, bytes_out = 0;
        for (auto& p : pkgs) {
            for (auto& e : p->entries()) {
                std::string err;
                auto data = p->read(e, err);
                if (!data) {
                    failures.push_back(std::format("{}: {}", p->path().filename().string(), err));
                    continue;
                }
                ++resources;
                compressed += e.compressed;
                bytes_out += data->size();
            }
        }
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        println("{} packages, {} resources ({} compressed), {:.1f} MB decoded in {} ms",
            pkgs.size(), resources, compressed, bytes_out / 1e6, ms);
    } else if (cmd == "types") {
        std::map<uint32_t, size_t> counts;
        for (auto& p : pkgs) for (auto& e : p->entries()) ++counts[e.key.type];
        for (auto& [t, n] : counts) println("  {:08X}  {}", t, n);
    } else if (cmd == "strings") {
        size_t tables = 0, strings = 0;
        for (auto& p : pkgs) {
            for (auto& e : p->entries()) {
                if (e.key.type != type_ids::TextList) continue;
                std::string err;
                auto data = p->read(e, err);
                auto t = data ? StringTable::parse(*data, err) : std::nullopt;
                if (!t) { failures.push_back(std::format("{}: {}", e.key, err)); continue; }
                ++tables;
                strings += t->count(1);
            }
        }
        println("{} STR# tables parsed, {} US English strings", tables, strings);
    } else if (cmd == "images") {
        std::map<std::string, size_t> formats;
        size_t decoded = 0;
        for (auto& p : pkgs) {
            for (auto& e : p->entries()) {
                if (e.key.type != type_ids::Image) continue;
                std::string err;
                auto data = p->read(e, err);
                if (!data) { failures.push_back(err); continue; }
                ++formats[image_format_name(detect_image_format(*data))];
                if (decode_image(*data, err)) ++decoded;
                else failures.push_back(std::format("{}: {}", e.key, err));
            }
        }
        for (auto& [f, n] : formats) println("  {:<8} {}", f, n);
        println("{} images decoded", decoded);
    } else if (cmd == "scenegraph") {
        const std::map<uint32_t, const char*> wanted = {
            {type_ids::ScenegraphCres, "CRES"}, {type_ids::ScenegraphShpe, "SHPE"}, {type_ids::ScenegraphGmnd, "GMND"},
            {type_ids::ScenegraphGmdc, "GMDC"}, {type_ids::ScenegraphTxmt, "TXMT"}};
        std::map<uint32_t, std::pair<size_t, size_t>> counts; // ok, partial
        std::map<std::string, size_t> unsupported;
        size_t primitives = 0;
        for (auto& p : pkgs) {
            for (auto& e : p->entries()) {
                if (!wanted.contains(e.key.type)) continue;
                std::string err;
                auto data = p->read(e, err);
                auto c = data ? sg::Collection::parse(*data, err) : std::nullopt;
                if (!c) {
                    failures.push_back(std::format("{} {}: {}", wanted.at(e.key.type), e.key, err));
                    continue;
                }
                if (c->complete) ++counts[e.key.type].first;
                else {
                    // Stopped at a block type genie does not read yet; the blocks before it are usable.
                    ++counts[e.key.type].second;
                    ++unsupported[err];
                }
                for (auto& b : c->blocks) primitives += b.primitives.size();
            }
        }
        for (auto& [t, n] : counts) println("  {}  {} parsed, {} partial", wanted.at(t), n.first, n.second);
        for (auto& [why, n] : unsupported) println("  partial x{}: {}", n, why);
        println("{} geometry primitives", primitives);
    } else {
        return usage();
    }

    if (!failures.empty()) {
        println("{} failures:", failures.size());
        for (size_t i = 0; i < failures.size() && i < 25; ++i) println("  {}", failures[i]);
        return 1;
    }
    return 0;
}

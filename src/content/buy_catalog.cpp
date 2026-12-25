#include "content/buy_catalog.h"

#include "content/lot_architecture.h"
#include "content/lot_fences.h"
#include "content/neighborhood.h"
#include "content/property_set.h"
#include "content/sim.h"
#include "content/string_table.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <utility>
#include <unordered_map>
#include <unordered_set>

namespace genie {

std::unordered_set<std::string> load_archway_models(const ResourceIndex& resources)
{
    std::unordered_set<std::string> out;
    std::unordered_set<uint32_t> groups;
    for (const ResourceKey& key : resources.keys_of_type(type_ids::ObjectDefinition)) {
        if (groups.contains(key.group)) continue;
        std::string error;
        auto d = resources.read(key, error);
        if (!d) continue;
        auto word = [&](size_t i) -> uint16_t {
            uint16_t v = 0;
            if (64 + i * 2 + 2 <= d->size()) std::memcpy(&v, d->data() + 64 + i * 2, 2);
            return v;
        };
        if (word(objd_field::BuildType) == build_type::Openings && (word(objd_field::BuildSubsort) & 0x10)) groups.insert(key.group);
    }
    for (uint32_t group : groups) {
        std::string error;
        auto data = resources.read(ResourceKey{type_ids::TextList, group, 0x85, 0}, error);
        auto list = data ? StringTable::parse(*data, error) : std::nullopt;
        if (!list) continue;
        for (size_t i = 0; i < list->count(1); ++i) {
            std::string name = list->get(i, 1).value_or("");
            if (name.empty()) continue;
            for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            out.insert(std::move(name));
        }
    }
    return out;
}

std::vector<BuyItem> load_buy_catalog(const ResourceIndex& resources, uint8_t language)
{
    std::vector<BuyItem> out;
    std::unordered_map<uint32_t, std::string> models; // group -> model name
    std::unordered_set<uint32_t> seen;
    auto model_of = [&](uint32_t group) -> const std::string& {
        auto m = models.find(group);
        if (m == models.end()) {
            std::string name;
            std::string error;
            if (auto data = resources.read(ResourceKey{type_ids::TextList, group, 0x85, 0}, error)) {
                if (auto list = StringTable::parse(*data, error)) {
                    for (size_t i = 0; i < list->count(1) && name.empty(); ++i) name = list->get(i, 1).value_or("");
                }
            }
            m = models.emplace(group, name).first;
        }
        return m->second;
    };
    auto is_fireplace = [&](uint32_t group) {
        std::string m = model_of(group);
        for (char& c : m) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return m.find("fireplace") != std::string::npos;
    };
    auto table = [&](uint32_t type, uint32_t group, uint32_t instance) -> std::optional<StringTable> {
        std::string error;
        auto data = resources.read(ResourceKey{type, group, instance, 0}, error);
        return data ? StringTable::parse(*data, error) : std::nullopt;
    };
    for (const ResourceKey& key : resources.keys_of_type(type_ids::ObjectDefinition)) {
        std::string error;
        auto d = resources.read(key, error);
        if (!d || d->size() < 64 + (objd_field::FunctionSubsort + 1) * 2) continue;
        auto word = [&](size_t i) -> uint16_t {
            uint16_t v = 0;
            if (64 + i * 2 + 2 <= d->size()) std::memcpy(&v, d->data() + 64 + i * 2, 2);
            return v;
        };
        BuyItem item;
        item.price = word(objd_field::Price);
        item.function_sort = word(objd_field::FunctionSort);
        item.build_type = word(objd_field::BuildType);
        item.build_subsort = word(objd_field::BuildSubsort);
        // Parts of bigger objects cost nothing; the whole is sold once.
        // Build mode's objects have a build type instead of a function
        // (fireplaces have neither, and are known by their model).
        if (item.price <= 0) continue;
        // (The swing set's parts carry its price too: it was on sale
        // thirteen times over, and a single part of it can't be swung on.)
        if (word(objd_field::MasterId) != 0 && word(objd_field::PartNumber) != 0xFFFF) continue;
        item.build = item.function_sort == 0;
        if (item.build && item.build_type == 0 && !is_fireplace(key.group)) continue;
        item.guid = static_cast<uint32_t>(word(objd_field::Guid)) | static_cast<uint32_t>(word(objd_field::Guid + 1)) << 16;
        if (!seen.insert(item.guid).second) continue;
        item.group = key.group;
        item.room_sort = word(objd_field::RoomSort);
        item.function_subsort = word(objd_field::FunctionSubsort);
        item.community_sort = word(objd_field::CommunitySort);
        for (size_t i = 0; i < item.ratings.size(); ++i) item.ratings[i] = static_cast<int16_t>(word(objd_field::RatingHunger + i));
        item.skills = word(objd_field::Skills);
        if (auto names = table(type_ids::CatalogStrings, key.group, word(objd_field::CatalogStrings))) {
            item.name = names->get(0, language).value_or("");
            item.description = names->get(1, language).value_or("");
        }
        if (item.name.empty()) continue;
        item.model = model_of(key.group);
        out.push_back(std::move(item));
    }
    // Build mode's floor and wall coverings: catalog entries of those types.
    for (const ResourceKey& key : resources.keys_of_type(type_ids::CatalogObject)) {
        std::string error;
        auto data = resources.read(key, error);
        auto props = data ? PropertySet::parse(*data, error) : std::nullopt;
        if (!props) continue;
        const std::string* type = props->get("type");
        if (!type || (*type != "floor" && *type != "wall")) continue;
        if (props->get_u32("showincatalog").value_or(1) == 0) continue;
        BuyItem item;
        item.build = true;
        item.kind = *type == "floor" ? BuyItem::Kind::Floor : BuyItem::Kind::Wall;
        item.guid = props->get_u32("guid").value_or(0);
        if (!item.guid || !seen.insert(item.guid).second) continue;
        item.price = static_cast<int>(props->get_u32("cost").value_or(0));
        if (const std::string* v = props->get("name")) item.name = *v;
        if (const std::string* v = props->get("description")) item.description = *v;
        if (const std::string* v = props->get("material")) item.material = *v;
        if (const std::string* v = props->get("subsort")) item.subsort = *v;
        // The name in the player's language, where the entry has one.
        if (language != 1) {
            const auto group = props->get_u32("stringsetgroupid"), instance = props->get_u32("stringsetid");
            if (group && instance) {
                if (auto names = table(type_ids::CatalogStrings, *group, *instance)) {
                    item.name = names->get(0, language).value_or(item.name);
                    item.description = names->get(1, language).value_or(item.description);
                }
            }
        }
        if (item.name.empty() || item.material.empty()) continue;
        out.push_back(std::move(item));
    }
    // Build mode's fences: catalog entries of their own type.
    for (const ResourceKey& key : resources.keys_of_type(type_ids::CatalogFence)) {
        std::string error;
        auto data = resources.read(key, error);
        auto props = data ? PropertySet::parse(*data, error) : std::nullopt;
        if (!props) continue;
        const std::string* type = props->get("type");
        if (!type || *type != "fence") continue;
        if (props->get_u32("showincatalog").value_or(1) == 0) continue;
        BuyItem item;
        item.build = true;
        item.kind = BuyItem::Kind::Fence;
        item.guid = props->get_u32("guid").value_or(0);
        if (!item.guid || !seen.insert(item.guid).second) continue;
        item.price = static_cast<int>(props->get_u32("cost").value_or(0));
        if (const std::string* v = props->get("name")) item.name = *v;
        if (const std::string* v = props->get("description")) item.description = *v;
        if (const std::string* v = props->get("rail")) item.model = *v;
        if (language != 1) {
            const auto group = props->get_u32("stringsetgroupid"), instance = props->get_u32("stringsetid");
            if (group && instance) {
                if (auto names = table(type_ids::CatalogStrings, *group, *instance)) {
                    item.name = names->get(0, language).value_or(item.name);
                    item.description = names->get(1, language).value_or(item.description);
                }
            }
        }
        if (item.name.empty() || item.model.empty()) continue;
        out.push_back(std::move(item));
    }
    // Terrain paints: ground covers brushed onto the lot.
    for (const ResourceKey& key : resources.keys_of_type(type_ids::CatalogTerrainPaint)) {
        std::string error;
        auto data = resources.read(key, error);
        auto props = data ? PropertySet::parse(*data, error) : std::nullopt;
        if (!props) continue;
        const std::string* type = props->get("type");
        if (!type || *type != "terrainPaint") continue;
        if (props->get_u32("showincatalog").value_or(1) == 0) continue;
        BuyItem item;
        item.build = true;
        item.kind = BuyItem::Kind::TerrainPaint;
        item.guid = props->get_u32("guid").value_or(0);
        if (!item.guid || !seen.insert(item.guid).second) continue;
        item.price = static_cast<int>(props->get_u32("cost").value_or(0));
        if (const std::string* v = props->get("name")) item.name = *v;
        if (const std::string* v = props->get("description")) item.description = *v;
        if (const std::string* v = props->get("texturetname")) item.material = *v;
        if (language != 1) {
            const auto group = props->get_u32("stringsetgroupid"), instance = props->get_u32("stringsetid");
            if (group && instance) {
                if (auto names = table(type_ids::CatalogStrings, *group, *instance)) {
                    item.name = names->get(0, language).value_or(item.name);
                    item.description = names->get(1, language).value_or(item.description);
                }
            }
        }
        if (item.name.empty() || item.material.empty()) continue;
        out.push_back(std::move(item));
    }
    // Roof patterns: one for the whole lot's roofs.
    for (const ResourceKey& key : resources.keys_of_type(type_ids::CatalogRoof)) {
        std::string error;
        auto data = resources.read(key, error);
        auto props = data ? PropertySet::parse(*data, error) : std::nullopt;
        if (!props) continue;
        const std::string* type = props->get("type");
        if (!type || *type != "roof") continue;
        if (props->get_u32("showincatalog").value_or(1) == 0) continue;
        BuyItem item;
        item.build = true;
        item.kind = BuyItem::Kind::Roof;
        item.guid = props->get_u32("guid").value_or(0);
        if (!item.guid || !seen.insert(item.guid).second) continue;
        item.price = static_cast<int>(props->get_u32("cost").value_or(0));
        if (const std::string* v = props->get("name")) item.name = *v;
        if (const std::string* v = props->get("description")) item.description = *v;
        if (const std::string* v = props->get("texturetop")) item.material = *v;
        if (language != 1) {
            const auto group = props->get_u32("stringsetgroupid"), instance = props->get_u32("stringsetid");
            if (group && instance) {
                if (auto names = table(type_ids::CatalogStrings, *group, *instance)) {
                    item.name = names->get(0, language).value_or(item.name);
                    item.description = names->get(1, language).value_or(item.description);
                }
            }
        }
        if (item.name.empty() || item.material.empty()) continue;
        out.push_back(std::move(item));
    }
    std::stable_sort(out.begin(), out.end(), [](const BuyItem& a, const BuyItem& b) {
        if (a.build != b.build) return !a.build;
        return a.price != b.price ? a.price < b.price : a.name < b.name;
    });
    return out;
}

int buy_sale_value(int price, uint16_t initial_depreciation, uint16_t depreciation_limit)
{
    // Its price less its first depreciation, but not below the value its
    // depreciation stops at.
    if (price <= 0) return 0;
    const int depreciated = price - static_cast<int>(initial_depreciation);
    return std::clamp(std::max(depreciated, static_cast<int>(depreciation_limit)), 0, price);
}

std::array<float, 2> snap_to_tiles(const std::array<float, 4>& outline, int quarter, float x, float y)
{
    // The outline turned (quarter turns counterclockwise, as the object's yaw).
    const int q = quarter & 3;
    float lo[2] = {1e9f, 1e9f}, hi[2] = {-1e9f, -1e9f};
    for (float ox : {outline[0], outline[2]}) {
        for (float oy : {outline[1], outline[3]}) {
            float p[2] = {ox, oy};
            for (int k = 0; k < q; ++k) p[0] = std::exchange(p[1], p[0]) * -1; // (x, y) -> (-y, x)
            for (int a = 0; a < 2; ++a) lo[a] = std::min(lo[a], p[a]), hi[a] = std::max(hi[a], p[a]);
        }
    }
    std::array<float, 2> out{};
    for (int a = 0; a < 2; ++a) {
        // The game keeps every object's origin in the middle of a tile (a
        // bigger object's in its first tile's): the tile that brings its
        // middle nearest the point.
        const float mid = (lo[a] + hi[a]) / 2;
        out[static_cast<size_t>(a)] = std::round((a == 0 ? x : y) - mid - 0.5f) + 0.5f;
    }
    return out;
}

} // namespace genie

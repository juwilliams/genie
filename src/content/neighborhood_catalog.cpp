#include "content/neighborhood_catalog.h"

#include "content/neighborhood_decorations.h"
#include "content/property_set.h"
#include "content/string_table.h"

#include <algorithm>
#include <cmath>

namespace genie {

std::vector<DecorationItem> load_decoration_catalog(const ResourceIndex& index, uint8_t language, bool all)
{
    std::vector<DecorationItem> out;
    for (const ResourceKey& key : index.keys_of_type(type_ids::NeighborhoodObject)) {
        std::string error;
        auto data = index.read(key, error);
        auto props = data ? PropertySet::parse(*data, error) : std::nullopt;
        if (!props) continue;
        auto u32 = [&](std::string_view k) { return props->get_u32(k).value_or(0); };
        auto str = [&](std::string_view k) {
            const std::string* v = props->get(k);
            return v ? *v : std::string();
        };
        if (!props->get_u32("guid") || (!all && (u32("showincatalog") == 0 || u32("deprecated") != 0))) continue;
        DecorationItem item;
        item.guid = u32("guid");
        item.model = str("modelname");
        if (item.model.size() > 5 && item.model.ends_with("_cres")) item.model.resize(item.model.size() - 5);
        item.sort = str("sort");
        item.on_road = u32("allowedonroad") != 0;
        item.in_lot = u32("allowedinlot") != 0;
        item.lot_clears = u32("removeonlotplop") != 0;
        item.surface = static_cast<int>(u32("placementsurface"));
        item.thumbnail = u32("thumbnailinstanceid");
        item.name = str("name");
        // Its name and description in the player's language.
        if (const uint32_t group = u32("stringsetgroupid")) {
            if (auto text = index.read(ResourceKey{type_ids::TextList, group, u32("stringsetid"), 0}, error)) {
                if (auto table = StringTable::parse(*text, error)) {
                    if (auto name = table->get(0, language); name && !name->empty()) item.name = *name;
                    item.description = table->get(1, language).value_or("");
                }
            }
        }
        if (item.model.empty()) continue;
        out.push_back(std::move(item));
    }
    std::sort(out.begin(), out.end(), [](const DecorationItem& a, const DecorationItem& b) { return a.guid < b.guid; });
    return out;
}

float ground_height(const LotSiteMap& map, float x, float y)
{
    if (map.heights.empty() || map.cells_x <= 0 || map.cells_y <= 0) return 0;
    constexpr float kCell = 10.0f;
    const float fx = std::clamp(x / kCell, 0.0f, static_cast<float>(map.cells_x) - 0.001f);
    const float fy = std::clamp(y / kCell, 0.0f, static_cast<float>(map.cells_y) - 0.001f);
    const int ix = static_cast<int>(fx), iy = static_cast<int>(fy);
    const float tx = fx - static_cast<float>(ix), ty = fy - static_cast<float>(iy);
    const float h0 = map.height(ix, iy) * (1 - tx) + map.height(ix + 1, iy) * tx;
    const float h1 = map.height(ix, iy + 1) * (1 - tx) + map.height(ix + 1, iy + 1) * tx;
    return h0 * (1 - ty) + h1 * ty;
}

DecorationProblem decoration_spot_problem(const DecorationItem& item, const LotSiteMap& map, float x, float y, bool on_lot)
{
    constexpr float kCell = 10.0f;
    using P = DecorationProblem;
    if (x < 0 || y < 0 || x >= map.cells_x * kCell || y >= map.cells_y * kCell) return P::OffMap;
    const std::pair<int, int> cell{static_cast<int>(std::floor(x / kCell)), static_cast<int>(std::floor(y / kCell))};
    if (on_lot && !item.in_lot) return P::OnLot;
    if (map.roads.contains(cell) && !item.on_road) return P::OnRoad;
    const bool wet = ground_height(map, x, y) < map.sea_level;
    if (item.surface == 0 && wet) return P::NeedsLand;
    if (item.surface == 1 && !wet) return P::NeedsWater;
    return P::None;
}

} // namespace genie

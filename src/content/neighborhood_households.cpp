#include "content/neighborhood_households.h"

#include "content/lot.h"
#include "content/neighborhood.h"
#include "content/object_state.h"
#include "content/resource_key.h"
#include "content/sim.h"
#include "content/string_table.h"

#include <algorithm>
#include <cstring>

namespace genie {
namespace {

uint32_t u32_at(std::span<const uint8_t> d, size_t at)
{
    uint32_t v = 0;
    std::memcpy(&v, d.data() + at, 4);
    return v;
}

// The black reaching in from a head shot's edges becomes see-through, as the game shows it.
void clear_background(Image& img)
{
    const int w = img.width, h = img.height;
    std::vector<uint8_t> seen(static_cast<size_t>(w) * h, 0);
    std::vector<int> stack;
    auto dark = [&](int i) {
        const uint8_t* p = &img.rgba[static_cast<size_t>(i) * 4];
        return std::max({p[0], p[1], p[2]}) < 14;
    };
    for (int x = 0; x < w; ++x) stack.insert(stack.end(), {x, (h - 1) * w + x});
    for (int y = 0; y < h; ++y) stack.insert(stack.end(), {y * w, y * w + w - 1});
    while (!stack.empty()) {
        const int i = stack.back();
        stack.pop_back();
        if (seen[static_cast<size_t>(i)] || !dark(i)) continue;
        seen[static_cast<size_t>(i)] = 1;
        img.rgba[static_cast<size_t>(i) * 4 + 3] = 0;
        const int x = i % w, y = i / w;
        if (x > 0) stack.push_back(i - 1);
        if (x + 1 < w) stack.push_back(i + 1);
        if (y > 0) stack.push_back(i - w);
        if (y + 1 < h) stack.push_back(i + w);
    }
}

} // namespace

std::optional<Household> parse_household(std::span<const uint8_t> d)
{
    // "IMAF", version, a word, the lot, the name's text list, the money, a
    // count, flags, then the members' GUIDs.
    if (d.size() < 36 || std::memcmp(d.data(), "IMAF", 4) != 0) return std::nullopt;
    Household h;
    h.lot = static_cast<int32_t>(u32_at(d, 12));
    h.funds = static_cast<int64_t>(u32_at(d, 20));
    h.flags = u32_at(d, 28);
    const uint32_t count = u32_at(d, 32);
    if (count > 64 || 36 + static_cast<size_t>(count) * 4 > d.size()) return std::nullopt;
    for (uint32_t i = 0; i < count; ++i) h.members.push_back(u32_at(d, 36 + static_cast<size_t>(i) * 4));
    return h;
}

const Household* NeighborhoodDirectory::household_on_lot(int32_t lot_id) const
{
    if (lot_id == 0) return nullptr;
    for (const Household& h : households) {
        if (h.lot == lot_id && h.playable()) return &h;
    }
    return nullptr;
}

const LotSummary* NeighborhoodDirectory::lot(int32_t id) const
{
    for (const LotSummary& l : lots) {
        if (l.id == id) return &l;
    }
    return nullptr;
}

std::vector<const Household*> NeighborhoodDirectory::unplaced() const
{
    std::vector<const Household*> out;
    for (const Household& h : households) {
        if (h.playable() && h.lot == 0) out.push_back(&h);
    }
    return out;
}

NeighborhoodDirectory::MoveIn NeighborhoodDirectory::move_in_check(int32_t lot_id) const
{
    const LotSummary* l = lot(lot_id);
    if (!l) return MoveIn::NoLot;
    if (l->community()) return MoveIn::Community;
    if (household_on_lot(lot_id)) return MoveIn::Occupied;
    return MoveIn::Ok;
}

bool NeighborhoodDirectory::move_in(uint32_t household, int32_t lot_id)
{
    if (move_in_check(lot_id) != MoveIn::Ok) return false;
    for (Household& h : households) {
        if (h.instance != household) continue;
        if (!h.playable() || h.lot != 0) return false;
        h.lot = lot_id;
        return true;
    }
    return false;
}

NeighborhoodDirectory load_neighborhood_directory(const DbpfPackage& hood, const std::filesystem::path& characters_folder,
    uint8_t language)
{
    NeighborhoodDirectory dir;
    std::unordered_map<uint32_t, StringTable> texts;
    for (const auto& e : hood.entries()) {
        std::string error;
        if (e.key.type == type_ids::Family) {
            auto data = hood.read(e, error);
            if (auto h = data ? parse_household(*data) : std::nullopt) {
                h->instance = e.key.instance;
                dir.households.push_back(std::move(*h));
            }
        } else if (e.key.type == type_ids::LotInfo) {
            auto data = hood.read(e, error);
            if (auto lot = data ? LotInfo::parse(*data, error) : std::nullopt) {
                dir.lots.push_back({lot->lot_id, lot->name, lot->description, lot->lot_type, lot->width, lot->depth});
            }
        } else if (e.key.type == type_ids::TextList) {
            auto data = hood.read(e, error);
            if (auto t = data ? StringTable::parse(*data, error) : std::nullopt) texts.emplace(e.key.instance, std::move(*t));
        } else if (e.key.type == type_ids::CatalogStrings) {
            // The neighborhood's own name and description.
            auto data = hood.read(e, error);
            if (auto t = data ? StringTable::parse(*data, error) : std::nullopt) {
                dir.name = t->get(0, language).value_or("");
                dir.description = t->get(1, language).value_or("");
            }
        }
    }
    for (Household& h : dir.households) {
        if (auto it = texts.find(h.instance); it != texts.end()) {
            h.name = it->second.get(0, language).value_or("");
            h.bio = it->second.get(1, language).value_or("");
        }
    }
    std::sort(dir.lots.begin(), dir.lots.end(), [](const LotSummary& a, const LotSummary& b) { return a.id < b.id; });
    if (!characters_folder.empty()) dir.characters = character_files_by_guid(characters_folder);
    return dir;
}

std::optional<SimCard> load_sim_card(const std::filesystem::path& character_file, uint8_t language)
{
    std::string error;
    auto package = DbpfPackage::open(character_file, error);
    if (!package) return std::nullopt;
    SimCard card;
    for (const auto& e : package->entries()) {
        if (e.key.type == type_ids::CatalogStrings && card.first_name.empty()) {
            auto data = package->read(e, error);
            if (auto t = data ? StringTable::parse(*data, error) : std::nullopt) {
                card.first_name = t->get(0, language).value_or("");
                card.last_name = t->get(2, language).value_or("");
            }
        } else if (e.key.type == type_ids::Image && !card.portrait) {
            auto data = package->read(e, error);
            auto img = data ? decode_image(*data, error) : std::nullopt;
            if (!img) continue;
            // The head shot is the first portrait with anything drawn.
            size_t drawn = 0;
            for (size_t i = 0; i + 3 < img->rgba.size(); i += 4) drawn += std::max({img->rgba[i], img->rgba[i + 1], img->rgba[i + 2]}) > 16 ? 1 : 0;
            if (drawn < img->rgba.size() / 4 / 40) continue;
            clear_background(*img);
            card.portrait = std::move(*img);
        }
    }
    return card;
}

} // namespace genie

// A family moving onto a lot from the Families bin.
//
// In the game a family moved in arrives at the curb: the lot opens with the
// Sims standing on the front walk by the mailbox, ready to play. A lot saved
// by the game keeps its Sims as objects in its package; a family new to the
// lot has none there yet, so its Sims are added to the lot's contents here,
// built from their character files like any other Sim (or, for Sims just
// made in Create a Sim, from the body made there), and kept for the rest of
// the session (the move isn't written to the lot's package yet).

#include "app/neighborhood_view.h"

#include "content/dbpf.h"
#include "content/hash.h"
#include "content/neighborhood_households.h"
#include "core/log.h"

#include <algorithm>
#include <cmath>
#include <format>

namespace genie {

int NeighborhoodView::add_sim_model(const std::string& key, const Model& model, SimRig rig)
{
    if (auto it = m_model_ids.find(key); it != m_model_ids.end()) return it->second;
    // As sim_model_id() sets up a Sim built from a character file.
    int id = m_model_renderer.add(model);
    m_model_renderer.set_sim(id);
    if (id >= 0 && !rig.skeleton.bones.empty()) {
        if (auto anim = animation(rig.idle_animation()); anim && anim->duration_ticks > 0) {
            AnimatedSim& sim = m_animated_sims[id];
            sim.model = model;
            sim.rig = std::move(rig);
            sim.animation = std::move(anim);
            sim.phase = static_cast<float>(id % 7) * 0.53f;
            sim.height = 0;
            for (const ModelMesh& mesh : model.meshes) {
                for (size_t v = 2; v < mesh.vertices.size(); v += 8) sim.height = std::max(sim.height, mesh.vertices[v]);
            }
            if (sim.height < 0.3f) sim.height = 1.7f;
            if (auto walk = animation(sim.rig.walk_animation()); walk && walk->duration_ticks > 0 && walk->walk_speed() > 0) {
                sim.walk_speed = walk->walk_speed();
                sim.walk = std::move(walk);
            }
            if (auto swim = animation(sim.rig.swim_animation()); swim && swim->duration_ticks > 0) sim.swim = std::move(swim);
        }
    }
    m_model_ids[key] = id;
    return id;
}

size_t NeighborhoodView::move_in_family(int32_t lot_id, const std::vector<MovingSim>& sims)
{
    if (sims.empty() || m_lot_residents.contains(lot_id)) return 0;
    const auto record = std::find_if(m_lots.begin(), m_lots.end(), [&](const LotRecord& l) { return l.id == lot_id; });
    if (record == m_lots.end() || !record->package) return 0;
    const LotRecord& lot = *record;
    if (m_selected >= 0 && m_lots[static_cast<size_t>(m_selected)].id == lot_id) {
        log::warn("Lot {} is open: the family moves in the next time it's opened", lot_id);
        return 0;
    }

    // The lot's contents as it opens, with its mailbox.
    auto cached = m_lot_contents.find(lot_id);
    if (cached == m_lot_contents.end()) cached = m_lot_contents.emplace(lot_id, build_lot_contents(lot)).first;
    std::vector<gfx::ModelInstance>& contents = cached->second;
    const gfx::Mat4 to_scene = gfx::Mat4::game_to_view() * lot.world;
    const gfx::Mat4 to_lot = to_scene.inverse();

    // Lot space: tiles from its corner, z up. The middle of the lot, and the
    // way in from the street (from the mailbox toward the middle).
    const gfx::Vec3 middle = lot.world.inverse().project({(lot.x0 + lot.x1) / 2, (lot.y0 + lot.y1) / 2, lot.z});
    gfx::Vec3 start{middle.x, middle.y, 0};
    gfx::Vec3 in{0, 1, 0};
    if (auto mail = m_lot_mailbox.find(lot_id); mail != m_lot_mailbox.end() && mail->second < contents.size()) {
        const gfx::Mat4& m = contents[mail->second].world;
        const gfx::Vec3 box = to_lot.project({m.m[12], m.m[13], m.m[14]});
        gfx::Vec3 d{middle.x - box.x, middle.y - box.y, 0};
        const float len = std::sqrt(d.x * d.x + d.y * d.y);
        if (len > 1e-3f) in = d * (1.0f / len);
        // A step and a half in from the mailbox, on its ground.
        start = {box.x + in.x * 1.5f, box.y + in.y * 1.5f, box.z};
    } else {
        log::info("Lot {} has no mailbox: the family stands in its middle", lot_id);
    }
    // Facing the house, side by side across the walk.
    const float yaw = std::atan2(-in.x, in.y);
    const gfx::Vec3 across{in.y, -in.x, 0};
    constexpr float kSpacing = 0.8f;

    struct Placed {
        int model = -1;
        const MovingSim* sim = nullptr;
    };
    std::vector<Placed> placed;
    for (size_t i = 0; i < sims.size(); ++i) {
        const MovingSim& s = sims[i];
        int model = -1;
        if (s.body && s.rig) model = add_sim_model(std::format("moved-in:{}:{}", lot_id, i), *s.body, *s.rig);
        else if (!s.character.empty()) model = sim_model_id(s.character);
        if (model < 0) {
            log::warn("{} can't move in: no body could be built",
                !s.first_name.empty() ? s.first_name : s.character.empty() ? std::string("A Sim") : s.character.stem().string());
            continue;
        }
        placed.push_back({model, &s});
    }
    auto& sim_ids = m_lot_sim_ids[lot_id];
    auto& sim_files = m_lot_sim_files[lot_id];
    std::vector<size_t>& residents = m_lot_residents[lot_id];
    for (size_t i = 0; i < placed.size(); ++i) {
        const float offset = (static_cast<float>(i) - static_cast<float>(placed.size() - 1) / 2) * kSpacing;
        const gfx::Vec3 at = start + across * offset;
        gfx::ModelInstance sim;
        sim.model = placed[i].model;
        sim.world = to_scene * gfx::Mat4::translation(at.x, at.y, at.z) * gfx::Mat4::rotation_z(yaw);
        const size_t k = contents.size();
        contents.push_back(sim);
        // No saved object yet: marked as a Sim (kept out of the lot's
        // neighborhood picture and its floors' visibility) with no object id.
        sim_ids[k] = 0;
        if (!placed[i].sim->character.empty()) sim_files[k] = placed[i].sim->character;
        residents.push_back(k);
        m_resident_sims[lot_id][k] = *placed[i].sim;
    }
    log::info("{} of {} Sims move into lot {}", placed.size(), sims.size(), lot_id);
    return placed.size();
}

const ObjectDefinition* NeighborhoodView::job_template(const std::filesystem::path& character)
{
    std::string error;
    const auto package = DbpfPackage::open(character, error);
    if (!package) return nullptr;
    for (const DbpfEntry& entry : package->entries()) {
        if (entry.key.type != type_ids::ObjectDefinition) continue;
        const auto data = package->read(entry, error);
        // The object it was made from, by its GUID (fields 29 and 30).
        constexpr size_t kFields = 64, kMadeFrom = kFields + 29 * 2;
        if (!data || data->size() < kMadeFrom + 4) continue;
        const uint8_t* at = data->data() + kMadeFrom;
        const uint32_t guid = at[0] | at[1] << 8 | at[2] << 16 | static_cast<uint32_t>(at[3]) << 24;
        const ObjectDefinition* made_from = m_definitions.find(guid);
        if (made_from && made_from->name.starts_with("NPC - ")) return made_from;
    }
    return nullptr;
}

int16_t NeighborhoodView::out_of_world(int16_t sim)
{
    // One brought before (the driver of the taxi that came earlier) and asked
    // for again: as if just made, out of the world with nothing it was doing.
    // Still standing on the lot, it couldn't be put at the wheel of a car
    // that wasn't shown yet, and the taxi drove off without a driver.
    for (Walker& w : m_walkers) {
        if (static_cast<int16_t>(w.object_id) != sim || w.household) continue;
        if (!w.away) end_activity(w);
        leave_seat(w);
        w.seat_pose = nullptr;
        w.overlays.clear();
        m_vm.contain(sim, 0, -1);
        place_walker(w, SimAntics::Put::Away, 0);
    }
    return sim;
}

std::optional<int16_t> NeighborhoodView::add_neighbor_sim(int16_t neighbor)
{
    // A townie the scripts bring onto the open lot (the shop's clerk, made
    // "out of world" and then placed by the register): built from its
    // character file like any Sim, out of sight until it's placed, and a
    // person object for the scripts with its saved person data.
    if (m_selected < 0) return std::nullopt;
    uint32_t guid = 0;
    for (const auto& [g, n] : m_neighbor_ids) {
        if (n == static_cast<uint16_t>(neighbor)) guid = g;
    }
    if (!guid) return std::nullopt;
    for (const auto& [id, o] : m_vm_objects) {
        if (o.person && o.guid == guid) return out_of_world(id); // already here
    }
    const auto character = m_hood_characters.find(guid);
    if (character == m_hood_characters.end()) return std::nullopt;
    // (Made while the walkers are gone through: room was kept for it.)
    if (m_walkers.size() >= m_walkers.capacity()) {
        log::warn("Neighbor {} can't come onto the lot: too many Sims brought already", neighbor);
        return std::nullopt;
    }
    const int model = sim_model_id(character->second);
    if (model < 0 || !m_animated_sims.contains(model)) {
        log::warn("Neighbor {} can't come onto the lot: no body could be built", neighbor);
        return std::nullopt;
    }
    // The person object: as the lot's other Sims are (their scripts,
    // tables and definition), with its own GUID and person data.
    const VmObject* like = nullptr;
    for (const auto& [id, o] : m_vm_objects) {
        if (o.person) {
            like = &o;
            break;
        }
    }
    if (!like) return std::nullopt;
    // One with a job (a firefighter) is a copy of the game's template for
    // it, and does what the template's own scripts say.
    const ObjectDefinition* job = job_template(character->second);
    while (m_vm_objects.count(m_next_script_object)) --m_next_script_object;
    VmObject o;
    o.id = m_next_script_object--;
    o.guid = guid;
    o.person = true;
    o.definition = like->definition;
    o.private_group = like->private_group;
    o.semi_group = like->semi_group;
    o.definition_instance = like->definition_instance;
    if (job) {
        o.definition = job->fields;
        o.private_group = job->group;
        o.semi_group = group_hash("PersonGlobals"); // as every character file names
        o.definition_instance = job->instance;
    }
    // Room for what scripts keep about it ("On the Job?", set as it's made).
    constexpr size_t kAttributes = 64;
    o.attributes.assign(std::max(like->attributes.size(), kAttributes), 0);
    o.data.assign(like->data.size(), 0);
    constexpr size_t kObjectId = 11;
    if (o.data.size() > kObjectId) o.data[kObjectId] = o.id;
    if (auto people = m_person_data.find(m_hood_folder); people != m_person_data.end()) {
        if (auto p = people->second.find(guid); p != people->second.end()) o.person_data = p->second;
    }
    if (o.person_data.size() < 256) o.person_data.resize(256, 0);
    // Rested and fed, as one arriving for work.
    o.motives = {};
    for (int m : {5, 6, 7, 8, 9, 13, 14, 15}) o.motives[static_cast<size_t>(m)] = 70;
    o.motives[3] = 70;
    o.motives_known = true;
    const int16_t id = o.id;
    m_vm_objects.emplace(id, std::move(o));

    // Drawn with the lot's contents, hidden until it's placed.
    const LotRecord& lot = m_lots[static_cast<size_t>(m_selected)];
    auto& contents = m_lot_contents[lot.id];
    const size_t offset = contents.size();
    const size_t at = m_lot_contents_start + offset;
    gfx::ModelInstance instance{model, m_lot_world};
    instance.visible = false;
    contents.push_back(instance);
    m_instances.insert(m_instances.begin() + static_cast<std::ptrdiff_t>(std::min(at, m_instances.size())), instance);
    if (m_plumbob_instance != SIZE_MAX && m_plumbob_instance >= at) ++m_plumbob_instance;
    auto& levels = m_lot_levels[lot.id];
    if (levels.content_level.size() < contents.size()) levels.content_level.resize(contents.size(), -1);
    if (levels.content_spots.size() < contents.size()) levels.content_spots.resize(contents.size());
    m_lot_sim_ids[lot.id][offset] = static_cast<uint16_t>(id);
    m_lot_sim_files[lot.id][offset] = character->second;
    Walker w;
    w.instance = at;
    w.model = model;
    w.object_id = static_cast<uint16_t>(id);
    w.household = false;
    w.away = true;
    w.character = character->second;
    w.motives = m_vm_objects[id].motives;
    w.motives_known = true;
    if (job) {
        constexpr size_t kMain = 1;
        const auto& functions = m_behaviors.functions(job->group, job->instance);
        if (functions.size() > kMain) w.job_tree = functions[kMain].second;
    }
    m_walkers.push_back(std::move(w));
    if (job) m_vm.run_init(id); // on the job, its Init says
    std::string name = character->second.stem().string();
    if (auto card = load_sim_card(character->second, 1)) name = card->first_name + " " + card->last_name;
    log::info("{} comes onto the lot for the scripts as object {}", name, id);
    return id;
}

void NeighborhoodView::arrive_by_taxi()
{
    // The travel controller's "Sub - Return Home", which the game runs for a
    // Sim back on its lot, and whose taxi (made for arriving, constant
    // 0x5306) it makes for a community lot too: the taxi drives up with the
    // Sim in it, and the Sim gets out.
    static constexpr uint32_t kTravelController = 0xAD522EB2;
    constexpr uint16_t kReturnHome = 0x2005;
    const std::vector<uint32_t> sims = std::move(m_to_arrive);
    m_to_arrive.clear();
    for (const uint32_t guid : sims) {
        const auto w = std::find_if(m_walkers.begin(), m_walkers.end(), [&](const Walker& x) {
            const auto o = m_vm_objects.find(static_cast<int16_t>(x.object_id));
            return x.object_id && o != m_vm_objects.end() && o->second.guid == guid;
        });
        if (w == m_walkers.end()) continue;
        const auto controller = m_vm.make_away(kTravelController);
        if (!controller) return;
        // Only its one script: its main sends a taxi to take a Sim away.
        std::erase(m_vm.pending_mains, *controller);
        log::info("Sim {} arrives by taxi", w->object_id);
        m_arrivals.push_back({w->object_id, w->level, w->x, w->y, w->z, w->yaw, m_animation_time, *controller});
        place_walker(*w, SimAntics::Put::Away, 0);
        Walker::Queued arrive;
        arrive.object = SIZE_MAX;
        arrive.hidden = *controller;
        arrive.action = "Arrive";
        arrive.tree = kReturnHome;
        arrive.autonomous = true;
        start_queued(*w, std::move(arrive));
    }
}

bool NeighborhoodView::taxi_to_come(const Walker& w) const
{
    constexpr double kPatience = 10; // seconds: then it's left to the script
    const auto a = std::find_if(m_arrivals.begin(), m_arrivals.end(), [&](const Arrival& x) { return x.sim == w.object_id; });
    if (a == m_arrivals.end() || !w.queued || !w.queued->hidden || m_animation_time - a->since > kPatience) return false;
    return !m_script_pickables.contains(w.queued->hidden);
}

void NeighborhoodView::update_arrivals()
{
    std::erase_if(m_arrivals, [&](const Arrival& a) {
        Walker* w = walker_by_id(a.sim);
        if (m_selected < 0) return true;
        if (!w) {
            m_vm.take_away(a.controller);
            return true;
        }
        if (w->activity || w->suspended) return false; // on its way still
        if (w->away) {
            // No way in for a taxi: the Sim is just there.
            log::info("Sim {} couldn't be brought by taxi", a.sim);
            leave_seat(*w);
            w->seat_pose = nullptr;
            w->away = false;
            w->level = a.level;
            w->x = a.x, w->y = a.y, w->z = a.z, w->yaw = a.yaw;
            place_walker(*w);
            show_walkers();
        }
        m_vm.take_away(a.controller);
        return true;
    });
}

void NeighborhoodView::bring_in_shopping()
{
    // The game has a Sim home from shopping carry it in: the lot's
    // transport controller's "Put Away" makes the basket the shop put away
    // as the family's shopping (an inventory token) again, in the Sim's
    // hand, and has the Sim put it away (the basket's own "Put Away": into
    // the fridge). Sims here come home without the taxi's arrival, so it's
    // done for them, with the basket's own scripts.
    // (The basket's "Add to Inventory" puts it away in the shopper's own
    // inventory, 0x0F, by its neighbor id.)
    constexpr uint32_t kBasket = kShoppingBasket;
    constexpr int kShopperInventory = 0x0F;
    constexpr size_t kNeighborId = 31, kPutAway = 0;
    const std::vector<uint32_t> home = std::move(m_shopping_home);
    m_shopping_home.clear();
    for (const uint32_t guid : home) {
        int16_t sim = 0;
        for (const auto& [id, o] : m_vm_objects) {
            if (o.person && o.guid == guid) sim = id;
        }
        const auto me = m_vm_objects.find(sim);
        if (!sim || me == m_vm_objects.end() || me->second.person_data.size() <= kNeighborId) continue;
        for (auto& [object, attributes] : m_vm.take_objects(kShopperInventory, me->second.person_data[kNeighborId], kBasket)) {
            if (object != kBasket) continue;
            const auto basket = m_vm.make_in_hand(object, sim);
            if (!basket) continue;
            if (auto b = m_vm_objects.find(*basket); b != m_vm_objects.end()) b->second.attributes = attributes;
            log::info("Sim {} brings home groceries ({} food units)", sim, attributes.empty() ? 0 : attributes[0]);
            if (m_vm.push_interaction) m_vm.push_interaction(sim, *basket, static_cast<int>(kPutAway), false, {});
        }
    }
}

bool NeighborhoodView::place_walker(Walker& w, SimAntics::Put how, int16_t ref)
{
    using Put = SimAntics::Put;
    if (how == Put::Away) {
        w.away = true;
        w.path.clear();
        w.next = 0;
        show_walkers();
        return true;
    }
    const auto by = m_vm.where ? m_vm.where(ref) : std::nullopt;
    if (!by) return false;
    const int level = by->level, cx = static_cast<int>(std::floor(by->x)), cy = static_cast<int>(std::floor(by->y));
    const int width = static_cast<int>(m_walk_map.width()), height = static_cast<int>(m_walk_map.height());
    const auto inside = [&](int tx, int ty) { return tx >= 0 && ty >= 0 && tx < width && ty < height; };
    const auto free = [&](int tx, int ty) {
        if (!m_walk_map.walkable(level, tx, ty)) return false;
        for (const Walker& o : m_walkers) {
            if (&o != &w && !o.away && o.level == level && static_cast<int>(std::floor(o.x)) == tx && static_cast<int>(std::floor(o.y)) == ty) return false;
        }
        return true;
    };
    // Breadth first from its tile, not through walls, ten tiles at most:
    // the nearest free tile of each ring.
    std::optional<std::array<int, 2>> spot;
    if (inside(cx, cy)) {
        std::vector<uint8_t> seen(static_cast<size_t>(width) * static_cast<size_t>(height), 0);
        std::vector<std::array<int, 2>> ring{{cx, cy}};
        seen[static_cast<size_t>(cy) * static_cast<size_t>(width) + static_cast<size_t>(cx)] = 1;
        for (int r = 0; r < 10 && !spot && !ring.empty(); ++r) {
            float best = 1e9f;
            for (const auto& t : ring) {
                const float d = std::hypot(static_cast<float>(t[0]) + 0.5f - by->x, static_cast<float>(t[1]) + 0.5f - by->y);
                if (free(t[0], t[1]) && d < best) best = d, spot = t;
            }
            std::vector<std::array<int, 2>> next;
            for (const auto& t : ring) {
                for (const auto& [dx, dy] : {std::pair{1, 0}, std::pair{-1, 0}, std::pair{0, 1}, std::pair{0, -1}}) {
                    const int nx = t[0] + dx, ny = t[1] + dy;
                    if (!inside(nx, ny) || m_walk_map.wall_between(level, t[0], t[1], dx, dy)) continue;
                    uint8_t& s = seen[static_cast<size_t>(ny) * static_cast<size_t>(width) + static_cast<size_t>(nx)];
                    if (s) continue;
                    s = 1;
                    next.push_back({nx, ny});
                }
            }
            ring = std::move(next);
        }
    }
    if (!spot) return false;
    w.x = static_cast<float>((*spot)[0]) + 0.5f;
    w.y = static_cast<float>((*spot)[1]) + 0.5f;
    w.level = level;
    w.z = m_walk_map.floor_height(level, w.x, w.y);
    // Facing what it was placed by (the Sim's front is its +Y).
    if (std::hypot(by->x - w.x, by->y - w.y) > 1e-3f) w.yaw = std::atan2(-(by->x - w.x), by->y - w.y);
    w.path.clear();
    w.next = 0;
    w.away = false;
    place_walker(w); // drawn there at once: a clerk stands waiting, not walking
    show_walkers();
    log::debug("Sim {} placed at ({:.1f}, {:.1f}) by {}", w.object_id, w.x, w.y, ref);
    return true;
}

} // namespace genie

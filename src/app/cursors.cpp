#include "app/cursors.h"

#include "content/game_install.h"
#include "core/log.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <fstream>
#include <map>
#include <string>

namespace genie {

namespace {

std::string lower(std::string_view s)
{
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::vector<uint8_t> read_file(const std::filesystem::path& path)
{
    std::ifstream in(path, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

SDL_Cursor* make_cursor(const CursorFrame& f)
{
    SDL_Surface* surface = SDL_CreateSurfaceFrom(f.width, f.height, SDL_PIXELFORMAT_RGBA32,
        const_cast<uint8_t*>(f.rgba.data()), f.width * 4);
    if (!surface) return nullptr;
    SDL_Cursor* cursor = SDL_CreateColorCursor(surface, f.hot_x, f.hot_y);
    SDL_DestroySurface(surface);
    return cursor;
}

} // namespace

const std::vector<std::string_view>& cursor_file_names(CursorKind kind)
{
    static const std::array<std::vector<std::string_view>, kCursorKindCount> names = [] {
        std::array<std::vector<std::string_view>, kCursorKindCount> n;
        auto set = [&](CursorKind k, std::vector<std::string_view> v) { n[static_cast<size_t>(k)] = std::move(v); };
        set(CursorKind::Arrow, {"arrow_8.cur", "arrow_1.cur", "arrow.cur"});
        set(CursorKind::Busy, {"hourglass_8.ani", "hourglass.cur"});
        set(CursorKind::Help, {"help.cur"});
        set(CursorKind::NoDrop, {"nodrop.cur"});
        set(CursorKind::Pan, {"pan.cur", "hand_8.cur"});
        set(CursorKind::RotateView, {"rotateview_8.cur", "rotateview_1.cur"});
        set(CursorKind::ScrollUp, {"up.cur"});
        set(CursorKind::ScrollDown, {"down.cur"});
        set(CursorKind::ScrollLeft, {"left.cur"});
        set(CursorKind::ScrollRight, {"right.cur"});
        set(CursorKind::ScrollUpLeft, {"upleft.cur"});
        set(CursorKind::ScrollUpRight, {"upright.cur"});
        set(CursorKind::ScrollDownLeft, {"downleft.cur"});
        set(CursorKind::ScrollDownRight, {"downright.cur"});
        set(CursorKind::LiveNothing, {"livenothing_8.cur", "livenothing_1.cur", "livenothing.cur"});
        set(CursorKind::WalkHere, {"walkhere_8.cur", "walkhere_1.cur"});
        set(CursorKind::LivePerson, {"liveperson_8.cur", "liveperson_1.cur", "liveperson.cur"});
        set(CursorKind::SelectSim, {"selectsim_8.cur", "selectsim_1.cur"});
        set(CursorKind::LiveObjectAvail, {"liveobjectavail_8.cur", "liveobjectavail_1.cur", "liveobjectavail.cur"});
        set(CursorKind::LiveObjectUnavail, {"liveobjectunavail_8.cur", "liveobjectunavail_1.cur", "liveobjectunavail.cur"});
        set(CursorKind::Hand, {"hand_8.cur", "hand_1.cur", "hand.cur"});
        set(CursorKind::HoldValid, {"closedhandgreen_8.cur", "simsmove_8.cur", "simsmove_1.cur", "simsmove.cur"});
        set(CursorKind::HoldInvalid, {"closedhandred_8.cur", "nodrop.cur"});
        set(CursorKind::RotateObject, {"simsrotate_8.cur", "simsrotate_1.cur", "simsrotate.cur"});
        set(CursorKind::Eyedropper, {"eyedroppertool_8.cur", "eyedroppertool_1.cur", "eyedroppertool.cur"});
        set(CursorKind::DesignTool, {"designtool_8.cur", "designtool_1.cur", "designtool.cur"});
        set(CursorKind::Bulldoze, {"bulldoze_8.cur", "bulldoze_1.cur", "bulldoze.cur"});
        set(CursorKind::RailingTool, {"railingtool_8.cur", "railingtool_1.cur"});
        set(CursorKind::MoveIn, {"movein.cur"});
        set(CursorKind::EvictFamily, {"evictfamily_8.cur", "evictfamily_1.cur", "evictfamily.cur"});
        set(CursorKind::MoveLotToCatalog, {"movelottocatalog_8.cur", "movelottocatalog_1.cur", "movelottocatalog.cur"});
        set(CursorKind::WorldValid, {"worldgreen_8.cur"});
        set(CursorKind::WorldInvalid, {"worldred_8.cur"});
        set(CursorKind::Taxi, {"taxi_8.cur", "taxi_1.cur", "taxi.cur"});
        return n;
    }();
    return names[static_cast<size_t>(kind)];
}

CursorSet::~CursorSet()
{
    release();
}

void CursorSet::release()
{
    // SDL keeps using the cursor set last, so go back to the system's first.
    if (m_current) SDL_SetCursor(SDL_GetDefaultCursor());
    m_current = nullptr;
    for (Loaded& l : m_cursors) {
        for (SDL_Cursor* c : l.frames) SDL_DestroyCursor(c);
        l = {};
    }
    m_shown = CursorKind::Count;
}

size_t CursorSet::load(const GameInstall& install)
{
    std::vector<std::filesystem::path> folders;
    for (const std::filesystem::path& res : install.resource_roots()) folders.push_back(res / "UI" / "Cursors");
    return load(folders);
}

size_t CursorSet::load(const std::vector<std::filesystem::path>& folders)
{
    release();
    // Every file by its lower-case name; a later folder's file replaces an earlier one's.
    std::map<std::string, std::filesystem::path> files;
    for (const std::filesystem::path& folder : folders) {
        std::error_code ec;
        for (const auto& entry : std::filesystem::directory_iterator(folder, ec)) {
            if (entry.is_regular_file(ec)) files[lower(entry.path().filename().string())] = entry.path();
        }
    }
    size_t found = 0;
    for (size_t k = 0; k < kCursorKindCount; ++k) {
        for (std::string_view name : cursor_file_names(static_cast<CursorKind>(k))) {
            auto it = files.find(std::string(name));
            if (it == files.end()) continue;
            std::string error;
            const std::vector<uint8_t> data = read_file(it->second);
            auto image = decode_cursor(data, error);
            if (!image) {
                log::warn("Cursor {}: {}", it->second.string(), error);
                continue;
            }
            Loaded loaded;
            for (const CursorFrame& f : image->frames) {
                SDL_Cursor* c = make_cursor(f);
                if (!c) {
                    log::warn("Cursor {}: {}", it->second.string(), SDL_GetError());
                    break;
                }
                loaded.frames.push_back(c);
            }
            if (loaded.frames.size() != image->frames.size()) {
                for (SDL_Cursor* c : loaded.frames) SDL_DestroyCursor(c);
                continue;
            }
            loaded.steps = std::move(image->steps);
            m_cursors[k] = std::move(loaded);
            ++found;
            break;
        }
    }
    log::info("Loaded {} of {} cursors from the game", found, kCursorKindCount);
    return found;
}

void CursorSet::show(CursorKind kind, double dt)
{
    if (!has(kind)) kind = CursorKind::Arrow;
    if (!has(kind)) return; // no game cursors: the system's pointer stays
    const Loaded& l = m_cursors[static_cast<size_t>(kind)];
    if (kind != m_shown) {
        m_shown = kind;
        m_step = 0;
        m_step_time = 0;
    } else if (l.steps.size() > 1) {
        m_step_time += dt;
        while (m_step_time >= l.steps[m_step].seconds) {
            m_step_time -= l.steps[m_step].seconds;
            m_step = (m_step + 1) % l.steps.size();
        }
    }
    const size_t frame = l.steps.empty() ? 0 : std::min(l.steps[m_step].frame, l.frames.size() - 1);
    SDL_Cursor* want = l.frames[frame];
    if (want != m_current) {
        SDL_SetCursor(want);
        m_current = want;
    }
}

} // namespace genie

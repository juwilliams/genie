#pragma once

#include "content/cursor_file.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <string_view>
#include <vector>

struct SDL_Cursor;

namespace genie {

class GameInstall;

// The mouse pointers the game shows for what a click would do. Each is one of
// the game's own cursor files under TSData/Res/UI/Cursors, read from the
// player's install (a later pack's copy replaces the base game's).
enum class CursorKind : uint8_t {
    Arrow,            // menus, panels, nothing to do
    Busy,             // loading (the animated hourglass)
    Help,
    NoDrop,
    // Camera
    Pan,              // right-drag grabs the ground
    RotateView,       // middle-drag (or Ctrl + right-drag) turns the view
    ScrollUp, ScrollDown, ScrollLeft, ScrollRight,
    ScrollUpLeft, ScrollUpRight, ScrollDownLeft, ScrollDownRight,
    // Live mode
    LiveNothing,      // nothing the picked Sim can do here
    WalkHere,         // floor the picked Sim can walk to
    LivePerson,       // a Sim to interact with
    SelectSim,        // one of the family's Sims, to pick
    LiveObjectAvail,  // an object with things to do
    LiveObjectUnavail,// an object with nothing to do
    // Buy mode
    Hand,             // an object that can be picked up
    HoldValid,        // holding an object where it can go
    HoldInvalid,      // holding an object where it can't
    RotateObject,     // turning the held object
    Eyedropper,
    // Build mode
    DesignTool,       // walls, rooms, floor and wall coverings
    Bulldoze,         // taking walls down (Ctrl)
    RailingTool,
    // Neighborhood
    MoveIn,
    EvictFamily,
    MoveLotToCatalog,
    WorldValid,
    WorldInvalid,
    Taxi,
    Count,
};

inline constexpr size_t kCursorKindCount = static_cast<size_t>(CursorKind::Count);

// The game's file names for each kind, best first: the 8-bit colour version,
// then the 1-bit one, then the old name (compared without case).
const std::vector<std::string_view>& cursor_file_names(CursorKind kind);

// Loads the cursors and shows the one asked for, playing animated ones.
// Kinds whose files are missing fall back to the arrow, and with no files at
// all the system's pointer stays.
class CursorSet {
public:
    CursorSet() = default;
    ~CursorSet();
    CursorSet(const CursorSet&) = delete;
    CursorSet& operator=(const CursorSet&) = delete;

    // Reads every cursor from the install's UI/Cursors folders. Returns how
    // many kinds were found.
    size_t load(const GameInstall& install);
    // Reads them from the given folders, later ones replacing earlier ones' files.
    size_t load(const std::vector<std::filesystem::path>& folders);

    bool has(CursorKind kind) const { return !m_cursors[static_cast<size_t>(kind)].frames.empty(); }
    // Shows `kind` (or the arrow when it's missing) and steps its animation.
    void show(CursorKind kind, double dt);
    CursorKind shown() const { return m_shown; }
    // Lets go of the cursors (before SDL shuts down), going back to the system's.
    void release();

private:
    struct Loaded {
        std::vector<SDL_Cursor*> frames;
        std::vector<CursorImage::Step> steps;
    };
    std::array<Loaded, kCursorKindCount> m_cursors{};
    CursorKind m_shown = CursorKind::Count;
    size_t m_step = 0;
    double m_step_time = 0;
    SDL_Cursor* m_current = nullptr;
};

} // namespace genie

#include "test_framework.h"

#include "app/broadcasts.h"
#include "content/movie.h"

#include <filesystem>
#include <fstream>

using namespace genie;
namespace fs = std::filesystem;

TEST_CASE("movies: what isn't one is refused")
{
    std::string error;
    CHECK(!Movie::parse({}, error));
    CHECK(!Movie::parse({'M', 'A', 'D', 'k', 0xFF, 0xFF, 0, 0, 1, 2, 3}, error));
    CHECK(!Movie::parse(std::vector<uint8_t>(64, 7), error));
}

TEST_CASE("broadcasts: channels come from the game's settings, and screens show one at a time")
{
    const fs::path res = fs::temp_directory_path() / "genie_test_broadcasts";
    fs::remove_all(res);
    fs::create_directories(res / "Movies" / "Music");
    fs::create_directories(res / "UserData" / "Config");
    std::ofstream(res / "Movies" / "Music" / "song.movie") << "not a movie";
    std::ofstream(res / "UserData" / "Config" / "Broadcast.ini") << "[Broadcasts]\n0=TVStation_Music\n[TVStation_Music]\nFolder=Music\n";
    Broadcasts b;
    b.load(res);
    CHECK(!b.has("tvstation_food"));
    b.show(4, "tvstation_music");
    b.update(0.1); // (its only movie is broken: nothing shows, nothing fails)
    b.hide(4);
    CHECK(!b.any());
    fs::remove_all(res);
}

#include "test_framework.h"

#include "core/config.h"

using genie::Config;

TEST_CASE("config parses full example")
{
    std::string err;
    auto cfg = Config::parse(R"({
        "gameDataPath": "C:/games/sims2",
        "window": { "width": 1920, "height": 1080, "fullscreen": true },
        "logLevel": "debug"
    })", err);
    CHECK(cfg.has_value());
    CHECK(cfg->game_data_path == std::filesystem::path("C:/games/sims2"));
    CHECK(cfg->window.width == 1920);
    CHECK(cfg->window.height == 1080);
    CHECK(cfg->window.fullscreen);
    CHECK(cfg->log_level == "debug");
}

TEST_CASE("config requires gameDataPath")
{
    std::string err;
    auto cfg = Config::parse(R"({ "window": { "width": 800, "height": 600 } })", err);
    CHECK(!cfg.has_value());
    CHECK(err.find("gameDataPath") != std::string::npos);
}

TEST_CASE("config rejects bad JSON and wrong types")
{
    std::string err;
    CHECK(!Config::parse("{ not json", err).has_value());
    CHECK(!Config::parse(R"({ "gameDataPath": 5 })", err).has_value());
    CHECK(!Config::parse(R"({ "gameDataPath": "x", "window": { "width": 0 } })", err).has_value());
}

TEST_CASE("config defaults window size")
{
    std::string err;
    auto cfg = Config::parse(R"({ "gameDataPath": "D:/sims2" })", err);
    CHECK(cfg.has_value());
    CHECK(cfg->window.width == 1280);
    CHECK(cfg->window.height == 720);
    CHECK(!cfg->window.fullscreen);
}

#include "test_framework.h"

#include "app/options_pages.h"
#include "content/audio.h"
#include "content/music_titles.h"
#include "content/resource_index.h"
#include "core/config.h"
#include "ui/ui_view.h"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>

using namespace genie;

namespace {

// An options page in the game's layout format (made up for the test): two
// radio groups, a mute box, a volume slider and the Default Settings button.
constexpr const char* kPage = R"(
<LEGACY clsid=0x49495e7f iid=IGZWinGen area=(0,0,600,300) >
<CHILDREN>
   <LEGACY clsid=GZWinGen iid=IGZWinGen id=0x000000a1 area=(10,10,160,80) caption="radio:edgeScrolling:bool:0:1" >
   <CHILDREN>
      <LEGACY clsid=GZWinBtn iid=IGZWinBtn id=0x00000001 area=(0,38,85,53) caption="Off" style=radiocheck >
      <LEGACY clsid=GZWinBtn iid=IGZWinBtn id=0x00000002 area=(0,55,85,70) caption="On" style=radiocheck >
   </CHILDREN>
   <LEGACY clsid=GZWinFlatRect iid=IGZWinFlatRect id=0x00000080 area=(200,10,350,80) caption="Lighting" style=nofill >
   <CHILDREN>
      <LEGACY clsid=GZWinBtn iid=IGZWinBtn id=0x00000083 area=(0,50,83,66) caption="High" style=radiocheck >
      <LEGACY clsid=GZWinBtn iid=IGZWinBtn id=0x00000081 area=(0,18,83,34) caption="Low" style=radiocheck >
      <LEGACY clsid=GZWinBtn iid=IGZWinBtn id=0x00000082 area=(0,34,83,50) caption="Medium" style=radiocheck >
   </CHILDREN>
   <LEGACY clsid=GZWinFlatRect iid=IGZWinFlatRect area=(10,100,60,200) caption="EnableDisableButtons" style=nofill >
   <CHILDREN>
      <LEGACY clsid=GZWinBtn iid=IGZWinBtn id=0x00000010 area=(9,12,29,26) caption="EnableVoice" style=radiocheck >
      <LEGACY clsid=GZWinBtn iid=IGZWinBtn id=0x00000012 area=(9,48,29,62) caption="EnableMusic" style=radiocheck >
   </CHILDREN>
   <LEGACY clsid=GZWinScrollbar2 iid=IGZWinScrollbar2 id=0x00000b41 area=(231,89,467,101) orientation=horizontal minvalue=0 maxvalue=105 visiblerange=5 value=0 >
   <LEGACY clsid=GZWinBtn iid=IGZWinBtn id=0xaabbccdd area=(560,260,590,290) caption="refresh" style=standard >
</CHILDREN>
)";

constexpr uint32_t kAudio = 0x49060f01, kGraphics = 0x49060f03;

} // namespace

TEST_CASE("options: each panel button opens its page")
{
    CHECK(options_pages::page_for_button(0x0000a241) == 0x49060f03);
    CHECK(options_pages::page_for_button(0x0000a242) == 0x49060f01);
    CHECK(options_pages::page_for_button(0x0000a243) == 0x49060f02);
    CHECK(options_pages::page_for_button(0x0000a245) == 0x49060f05);
    CHECK(options_pages::page_for_button(0x0000a210) == 0);
}

TEST_CASE("options: radio groups, mute boxes and sliders change the settings")
{
    ResourceIndex resources;
    ui::View page(nullptr, resources);
    std::string error;
    CHECK(page.load_text(kPage, error));
    Config config;
    config.game_data_path = "x";
    // The game's defaults until something is picked.
    CHECK(options_pages::value(config, options_pages::kEdgeScrolling) == 1);
    CHECK(options_pages::value(config, options_pages::kLighting) == 2);
    options_pages::show(page, kGraphics, config);

    // Choices count top to bottom, whatever order the layout lists them in.
    CHECK(options_pages::click(page, kGraphics, *page.find(0x81), config));
    CHECK(config.options.at("graphics.Lighting") == 0);
    CHECK(options_pages::click(page, kGraphics, *page.find(0x82), config));
    CHECK(config.options.at("graphics.Lighting") == 1);
    // Picking what's already picked changes nothing.
    CHECK(!options_pages::click(page, kGraphics, *page.find(0x82), config));
    // The game's own names for its settings.
    ui::Element* off = page.find(0xa1)->children[0].get();
    CHECK(options_pages::click(page, kGraphics, *off, config));
    CHECK(config.options.at("edgeScrolling") == 0);

    // Audio: a mute box toggles; the slider is the volume.
    CHECK(options_pages::click(page, kAudio, *page.find(0x12), config));
    CHECK(options_pages::value(config, options_pages::kMuteMusic) == 1);
    CHECK(options_pages::click(page, kAudio, *page.find(0x12), config));
    CHECK(options_pages::value(config, options_pages::kMuteMusic) == 0);
    page.set_scroll_value(page.find(0xb41), 25);
    CHECK(options_pages::click(page, kAudio, *page.find(0xb41), config));
    CHECK(std::abs(config.volume.music - 0.25f) < 1e-4f);
    // The slider stops at its end less its visible range.
    page.set_scroll_value(page.find(0xb41), 500);
    CHECK(std::abs(page.scroll_value(*page.find(0xb41)) - 100) < 1e-4f);

    // Default Settings puts the page back.
    CHECK(options_pages::click(page, kAudio, *page.find(0xaabbccdd), config));
    CHECK(std::abs(config.volume.music - Config::Volumes{}.music) < 1e-4f);
    CHECK(std::abs(page.scroll_fraction(*page.find(0xb41)) - Config::Volumes{}.music) < 1e-4f);
}

TEST_CASE("options: settings are saved into the config file, keeping the rest")
{
    const auto path = std::filesystem::temp_directory_path() / "genie_options_test.json";
    {
        std::ofstream out(path);
        out << R"({"gameDataPath": "C:/Games/Sims2", "window": {"width": 1600, "height": 900}})";
    }
    std::string error;
    auto config = Config::load(path, error);
    CHECK(config.has_value());
    if (!config) return;
    config->options["graphics.Lighting"] = 0;
    config->options["edgeScrolling"] = 0;
    config->volume.music = 0.3f;
    CHECK(config->save_settings(path, error));
    auto again = Config::load(path, error);
    CHECK(again.has_value());
    if (!again) return;
    CHECK(again->window.width == 1600 && again->game_data_path == "C:/Games/Sims2");
    CHECK(again->option("graphics.Lighting", 2) == 0 && again->option("edgeScrolling", 1) == 0);
    CHECK(std::abs(again->volume.music - 0.3f) < 1e-4f);
    std::filesystem::remove(path);
}

namespace {

// The Audio page's music part, as the game lays it out (trimmed): the five
// music buttons, the station column with its one button, the list and its
// bar, and where the list goes for the screens' music.
constexpr const char* kMusicPage = R"(
<LEGACY clsid=0x49495e7f iid=IGZWinGen area=(0,0,452,429) >
<CHILDREN>
   <LEGACY clsid=GZWinBtn iid=IGZWinBtn id=0x00000999 area=(31,214,134,398) caption="WingenPlacement" style=standard >
   <LEGACY clsid=GZWinBtn iid=IGZWinBtn id=0x00000d06 area=(34,166,76,205) caption="stereo" style=toggle >
   <LEGACY clsid=GZWinBtn iid=IGZWinBtn id=0x00000d02 area=(74,166,116,205) caption="buy" style=toggle >
   <LEGACY clsid=GZWinFlatRect iid=IGZWinFlatRect area=(29,43,57,130) caption="EnableDisableButtons" style=nofill >
   <CHILDREN>
      <LEGACY clsid=GZWinBtn iid=IGZWinBtn id=0x00000010 area=(4,8,24,22) caption="voice" style=radiocheck >
   </CHILDREN>
   <LEGACY clsid=GZWinFlatRect iid=IGZWinFlatRect id=0x00000100 area=(21,204,347,414) style=nofill winflag_visible=no >
   <LEGACY clsid=GZWinFlatRect iid=IGZWinFlatRect id=0x00000200 area=(12,204,408,414) style=nofill >
   <LEGACY clsid=GZWinGen iid=IGZWinGen id=0x0cc3ba9b area=(134,214,400,398) >
   <CHILDREN>
      <LEGACY clsid=GZWinScrollbar2 iid=IGZWinScrollbar2 id=0x00000299 area=(247,0,259,184) orientation=vertical minvalue=0 maxvalue=256 visiblerange=24 value=0 >
      <LEGACY clsid=GZWinFlatRect iid=IGZWinFlatRect id=0x00000297 area=(5,4,238,58) style=nofill >
   </CHILDREN>
   <LEGACY clsid=GZWinFlatRect iid=IGZWinFlatRect id=0x00000400 area=(30,224,138,408) style=nofill >
   <CHILDREN>
      <LEGACY clsid=GZWinBtn iid=IGZWinBtn id=0x00000201 area=(0,0,110,20) style=toggle showcaption=yes >
   </CHILDREN>
   <LEGACY clsid=GZWinScrollbar2 iid=IGZWinScrollbar2 id=0x00000b11 area=(72,135,278,147) orientation=horizontal minvalue=1 maxvalue=4 visiblerange=1 value=1 >
</CHILDREN>
)";

ResourceKey song(uint32_t n) { return {type_ids::Audio, 0xff000000, 0x100 + n, 0xabc}; }

} // namespace

TEST_CASE("options: a playlist names its list, then its songs, by instance pairs")
{
    const uint8_t data[] = {3, 0, 0, 0, 0xdd, 0x0c, 0x84, 0xff, 0x57, 0x53, 0xed, 0xb6, 0, 0, 0, 0, 0, 0, 0, 0, 0x9e, 0xad, 0x82, 0xff, 0xf5, 0xe7, 0xbf, 0xde,
        1, 2}; // a cut-off fourth pair is left out
    const auto pairs = parse_music_playlist(data);
    CHECK(pairs.size() == 3);
    CHECK(pairs[0].first == 0xff840cdd && pairs[0].second == 0xb6ed5357);
    CHECK(pairs[1].first == 0 && pairs[1].second == 0);
    CHECK(pairs[2].first == 0xff82ad9e && pairs[2].second == 0xdebfe7f5);
    CHECK(music_lists::is_station(0x0cdd));
    CHECK(!music_lists::is_station(music_lists::kBuy) && !music_lists::is_station(music_lists::kSplash));
}

TEST_CASE("options: the Audio page lists the stations' and screens' songs, each with a tick")
{
    std::vector<MusicList> lists;
    lists.push_back({music_lists::kBuy, "Buy", {{"First Volley", song(1)}, {"Sim Heaven", song(2)}}});
    lists.push_back({0x6dce, "Salsa", {{"Bonito", song(3)}, {"Cherry ChaCha", song(4)}, {"Dance the Dawn", song(5)}, {"Heat of the Heart", song(6)}}});
    lists.push_back({0x0cdd, "Techno", {{"Banana Blaster", song(7)}}});
    std::vector<ResourceKey> played;
    options_pages::set_music(&lists, [&](const ResourceKey& k) { played.push_back(k); });

    ResourceIndex resources;
    ui::View page(nullptr, resources);
    std::string error;
    CHECK(page.load_text(kMusicPage, error));
    Config config;
    options_pages::show(page, kAudio, config);

    // The stereo's first: a button for each station, the first picked.
    CHECK(page.find(0x400)->children.size() == 2);
    const ui::Element* salsa = page.find(0x400)->children[0].get();
    const ui::Element* techno = page.find(0x400)->children[1].get();
    CHECK(page.caption(*salsa) == "Salsa" && page.caption(*techno) == "Techno");
    CHECK(techno->area.y > salsa->area.y);
    // Three rows fit; Salsa's first three songs, all ticked.
    CHECK(page.find(0x3102) && !page.find(0x3103));
    CHECK(page.caption(*page.find(0x3200)) == "Bonito");
    CHECK(page.find(0x3100)->get_bool("winflag_visible", true));
    CHECK(page.find(0x0cc3ba9b)->area.x == 134);
    CHECK(!page.find(0x999)->get_bool("winflag_visible", true));

    // Turning a song off and on.
    CHECK(options_pages::click(page, kAudio, *page.find(0x3101), config));
    CHECK(!options_pages::track_enabled(config, 0x6dce, song(4)));
    CHECK(options_pages::track_enabled(config, 0x6dce, song(3)));
    CHECK(options_pages::click(page, kAudio, *page.find(0x3101), config));
    CHECK(options_pages::track_enabled(config, 0x6dce, song(4)));
    CHECK(!options_pages::click(page, kAudio, *page.find(0x3101), config) == false);

    // Scrolling the list to its end shows the fourth song.
    page.set_scroll_fraction(page.find(0x299), 1.0f);
    CHECK(!options_pages::click(page, kAudio, *page.find(0x299), config));
    CHECK(page.caption(*page.find(0x3202)) == "Heat of the Heart");

    // A name plays the song.
    CHECK(!options_pages::click(page, kAudio, *page.find(0x3202), config));
    CHECK(played.size() == 1 && played[0] == song(6));

    // Another station; then Buy mode's music, where the list moves over.
    CHECK(!options_pages::click(page, kAudio, *techno, config));
    CHECK(page.caption(*page.find(0x3200)) == "Banana Blaster");
    CHECK(!page.find(0x3101)->get_bool("winflag_visible", true));
    CHECK(!options_pages::click(page, kAudio, *page.find(0xd02), config));
    CHECK(page.caption(*page.find(0x3201)) == "Sim Heaven");
    CHECK(page.find(0x0cc3ba9b)->area.x == 31);
    CHECK(!page.find(0x400)->get_bool("winflag_visible", true));
    CHECK(page.find(0x100)->get_bool("winflag_visible", true));
    CHECK(options_pages::click(page, kAudio, *page.find(0x3100), config));
    CHECK(!options_pages::track_enabled(config, music_lists::kBuy, song(1)));

    // Audio Quality has three steps; an old percentage still reads.
    page.set_scroll_value(page.find(0xb11), 1.2f);
    CHECK(options_pages::click(page, kAudio, *page.find(0xb11), config));
    CHECK(options_pages::audio_quality(config) == 1);
    config.options[options_pages::kAudioQuality] = 100;
    CHECK(options_pages::audio_quality(config) == 3);
    config.options.erase(options_pages::kAudioQuality);
    CHECK(options_pages::audio_quality(config) == 3);

    options_pages::set_music(nullptr, {});
}

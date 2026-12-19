#include "test_framework.h"

#include "app/options_pages.h"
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

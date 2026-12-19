#include "app/options_pages.h"

#include "core/log.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <functional>
#include <map>
#include <vector>

namespace genie::options_pages {
namespace {

constexpr uint32_t kGraphicsPage = 0x49060f03, kAudioPage = 0x49060f01, kGamePage = 0x49060f02, kCameraPage = 0x49060f05,
                   kCreditsPage = 0x49060f08;

constexpr uint32_t kDefaultSettings = 0xaabbccdd; // the round arrow on every page
constexpr uint32_t kApplyChanges = 0x2d1a5296;    // Graphics
// Audio: the sliders, and the mute boxes beside them.
constexpr uint32_t kVoicesSlider = 0x00000b31, kEffectsSlider = 0x00000b01, kMusicSlider = 0x00000b41,
                   kAmbienceSlider = 0x00000b21, kQualitySlider = 0x00000b11;
constexpr uint32_t kMuteVoicesBox = 0x10, kMuteEffectsBox = 0x11, kMuteMusicBox = 0x12, kMuteAmbienceBox = 0x13;
// Game: the free will choices shown (the other set is for houses where it can't change).
constexpr uint32_t kFreeWillShown = 0xedfa259b, kFreeWillHidden = 0xedfa25b0;
// Graphics: smooth edges, a slider with Less and More.
constexpr uint32_t kSmoothEdges = 0xecd97afe, kSmoothLess = 0x2e10c53d, kSmoothMore = 0x2e10c541;
// Camera: the longest video, with its up and down arrows and number.
constexpr uint32_t kVideoUp = 0x51, kVideoDown = 0x52;

constexpr const char* kAudioQuality = "audio.quality";
constexpr const char* kSmoothEdgesName = "graphics.smoothEdges";
constexpr const char* kVideoSeconds = "camera.videoSeconds";
constexpr const char* kFreeWill = "freeWill";

const char* prefix_of(uint32_t page)
{
    switch (page) {
    case kGraphicsPage: return "graphics";
    case kAudioPage: return "audio";
    case kGamePage: return "game";
    case kCameraPage: return "camera";
    default: return "options";
    }
}

bool is_radio(const ui::Element& e)
{
    return e.clsid == "GZWinBtn" && e.get("style").value_or("") == "radiocheck";
}

// One setting's radio buttons, top to bottom.
struct Group {
    std::string name;
    const ui::Element* holder = nullptr;
    std::vector<const ui::Element*> choices;
};

std::vector<Group> groups_of(ui::View& page, uint32_t page_id)
{
    std::vector<Group> out;
    std::function<void(const ui::Element&)> walk = [&](const ui::Element& e) {
        std::vector<const ui::Element*> choices;
        for (const auto& c : e.children) {
            // Radio buttons above the group's box are its heading (the Camera page's).
            if (is_radio(*c) && c->area.y >= 0) choices.push_back(c.get());
        }
        const std::string caption(e.get("caption").value_or(""));
        // The Audio page's mute boxes stand alone, each its own setting.
        const bool mutes = caption == "EnableDisableButtons";
        if (choices.size() >= 2 && !mutes && e.id != kFreeWillHidden) {
            std::stable_sort(choices.begin(), choices.end(), [](const ui::Element* a, const ui::Element* b) {
                return a->area.y != b->area.y ? a->area.y < b->area.y : a->area.x < b->area.x;
            });
            Group g;
            g.holder = &e;
            g.choices = std::move(choices);
            if (e.id == kFreeWillShown) {
                g.name = kFreeWill;
            } else if (caption.starts_with("radio:")) {
                // The game names these itself: "radio:<name>:bool:0:1".
                const size_t end = caption.find(':', 6);
                g.name = caption.substr(6, end == std::string::npos ? std::string::npos : end - 6);
            } else {
                g.name = std::format("{}.{}", prefix_of(page_id), caption.empty() ? std::format("{:08x}", e.id) : caption);
            }
            out.push_back(std::move(g));
        }
        for (const auto& c : e.children) walk(*c);
    };
    if (ui::Element* root = page.root()) walk(*root);
    return out;
}

float* volume_for(uint32_t slider, Config& config)
{
    switch (slider) {
    case kVoicesSlider: return &config.volume.voices;
    case kEffectsSlider: return &config.volume.effects;
    case kMusicSlider: return &config.volume.music;
    case kAmbienceSlider: return &config.volume.ambience;
    default: return nullptr;
    }
}

const char* mute_for(uint32_t box)
{
    switch (box) {
    case kMuteVoicesBox: return kMuteVoices;
    case kMuteEffectsBox: return kMuteEffects;
    case kMuteMusicBox: return kMuteMusic;
    case kMuteAmbienceBox: return kMuteAmbience;
    default: return nullptr;
    }
}

void show_video_seconds(ui::View& page, const Config& config)
{
    std::function<ui::Element*(ui::Element&)> find_edit = [&](ui::Element& e) -> ui::Element* {
        if (e.clsid == "GZWinTextEdit") return &e;
        for (auto& c : e.children) {
            if (ui::Element* f = find_edit(*c)) return f;
        }
        return nullptr;
    };
    if (ui::Element* root = page.root()) {
        if (ui::Element* edit = find_edit(*root)) page.set_text(edit, std::format("{}", value(config, kVideoSeconds)));
    }
}

} // namespace

uint32_t page_for_button(uint32_t button)
{
    switch (button) {
    case 0x0000a241: return kGraphicsPage;
    case 0x0000a242: return kAudioPage;
    case 0x0000a243: return kGamePage;
    case 0x0000a245: return kCameraPage;
    case 0x0000a246: return kCreditsPage;
    default: return 0;
    }
}

int default_value(const std::string& name)
{
    // As a new install of the game starts.
    static const std::map<std::string, int> defaults = {
        {"graphics.Shadows", 2}, {"graphics.Lighting", 2}, {"graphics.Graphic Effects", 2}, {"graphics.Sim/Object Detail", 1},
        {"graphics.Texture Detail", 2}, {"graphics.Reflections", 1}, {"graphics.UI Transparency", 1}, {"graphics.Square pixels", 0},
        {"graphics.Object Hiding", 1}, {kSmoothEdgesName, 0},
        {"quickTips", 1}, {"edgeScrolling", 1}, {"allowCustomContent", 1}, {"autoLogin", 0}, {"simInBackground", 0},
        {"rotateCameraSims1Mode", 0}, {kFreeWill, 1},
        {"camera.PIP", 0}, {"camera.Special Event Cam", 0}, {"camera.Neighborhood Camera Drift", 0}, {"camera.Snapshot size", 1},
        {"camera.Snapshot Picture Quality", 2}, {"camera.video size", 1}, {"camera.Video Sound Capture", 0},
        {"camera.Video quality", 1}, {kVideoSeconds, 30},
        {kAudioQuality, 100},
    };
    auto it = defaults.find(name);
    return it == defaults.end() ? 0 : it->second;
}

void show(ui::View& page, uint32_t page_id, const Config& config)
{
    for (const Group& g : groups_of(page, page_id)) {
        const int v = std::clamp(value(config, g.name), 0, static_cast<int>(g.choices.size()) - 1);
        for (size_t i = 0; i < g.choices.size(); ++i) page.set_latched(g.choices[i], static_cast<int>(i) == v);
    }
    switch (page_id) {
    case kAudioPage: {
        Config c = config;
        for (uint32_t id : {kVoicesSlider, kEffectsSlider, kMusicSlider, kAmbienceSlider}) {
            if (float* v = volume_for(id, c)) page.set_scroll_fraction(page.find(id), *v);
        }
        page.set_scroll_fraction(page.find(kQualitySlider), static_cast<float>(value(config, kAudioQuality)) / 100.0f);
        for (uint32_t id : {kMuteVoicesBox, kMuteEffectsBox, kMuteMusicBox, kMuteAmbienceBox}) {
            page.set_latched(page.find(id), value(config, mute_for(id)) != 0);
        }
        break;
    }
    case kGamePage:
        if (ui::Element* hidden = page.find(kFreeWillHidden)) hidden->set("winflag_visible", "no");
        break;
    case kGraphicsPage:
        page.set_scroll_fraction(page.find(kSmoothEdges), static_cast<float>(value(config, kSmoothEdgesName)) / 100.0f);
        break;
    case kCameraPage: show_video_seconds(page, config); break;
    default: break;
    }
}

bool click(ui::View& page, uint32_t page_id, const ui::Element& b, Config& config)
{
    // A choice in a group.
    for (const Group& g : groups_of(page, page_id)) {
        for (size_t i = 0; i < g.choices.size(); ++i) {
            if (g.choices[i] != &b) continue;
            for (const ui::Element* c : g.choices) page.set_latched(c, c == &b);
            const int before = value(config, g.name);
            config.options[g.name] = static_cast<int>(i);
            log::info("Option {} set to {}", g.name, i);
            return before != static_cast<int>(i);
        }
    }
    if (b.id == kDefaultSettings) {
        // Every setting of this page back to the game's own.
        for (const Group& g : groups_of(page, page_id)) config.options.erase(g.name);
        if (page_id == kAudioPage) {
            const Config::Volumes fresh;
            config.volume.voices = fresh.voices;
            config.volume.effects = fresh.effects;
            config.volume.music = fresh.music;
            config.volume.ambience = fresh.ambience;
            for (const char* m : {kMuteVoices, kMuteEffects, kMuteMusic, kMuteAmbience}) config.options.erase(m);
            config.options.erase(kAudioQuality);
        }
        if (page_id == kGraphicsPage) config.options.erase(kSmoothEdgesName);
        if (page_id == kCameraPage) config.options.erase(kVideoSeconds);
        show(page, page_id, config);
        log::info("Options page {:08X} back to its defaults", page_id);
        return true;
    }
    if (b.id == kApplyChanges && page_id == kGraphicsPage) return true;
    if (page_id == kAudioPage) {
        if (float* v = volume_for(b.id, config); v && ui::View::is_scrollbar(b)) {
            *v = page.scroll_fraction(b);
            return true;
        }
        if (b.id == kQualitySlider && ui::View::is_scrollbar(b)) {
            config.options[kAudioQuality] = static_cast<int>(std::lround(page.scroll_fraction(b) * 100));
            return true;
        }
        if (const char* mute = mute_for(b.id); mute && is_radio(b)) {
            const int muted = value(config, mute) ? 0 : 1;
            config.options[mute] = muted;
            page.set_latched(&b, muted != 0);
            return true;
        }
    }
    if (page_id == kGraphicsPage) {
        const ui::Element* slider = page.find(kSmoothEdges);
        if (&b == slider || b.id == kSmoothLess || b.id == kSmoothMore) {
            if (b.id == kSmoothLess) page.set_scroll_fraction(slider, page.scroll_fraction(*slider) - 0.1f);
            if (b.id == kSmoothMore) page.set_scroll_fraction(slider, page.scroll_fraction(*slider) + 0.1f);
            if (slider) config.options[kSmoothEdgesName] = static_cast<int>(std::lround(page.scroll_fraction(*slider) * 100));
            return true;
        }
    }
    if (page_id == kCameraPage && (b.id == kVideoUp || b.id == kVideoDown)) {
        const int seconds = std::clamp(value(config, kVideoSeconds) + (b.id == kVideoUp ? 5 : -5), 5, 600);
        config.options[kVideoSeconds] = seconds;
        show_video_seconds(page, config);
        return true;
    }
    const std::string_view tip = b.get("tiptext").value_or("");
    log::info("{} isn't available yet", tip.empty() ? std::string_view("That option") : tip);
    return false;
}

} // namespace genie::options_pages

#include "app/options_pages.h"

#include "core/log.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <format>
#include <functional>
#include <map>
#include <memory>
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
// Audio: the music. Five buttons pick whose music is listed (the stereo's
// stations, Buy, Build, the neighborhood, Create a Family); the stereo's
// stations are a column of buttons (copies of one), and the songs a list with
// a tick each, scrolled by its bar. The panel and frame drawn behind and over
// the list are the stereo's (wide) or the others' (narrow), and the list sits
// where WingenPlacement marks when it's not the stereo's.
constexpr uint32_t kStereoMusic = 0x0d06, kBuyMusic = 0x0d02, kBuildMusic = 0x0d03, kNeighborhoodMusic = 0x0d04,
                   kCreateAFamilyMusic = 0x0d05;
constexpr uint32_t kOtherPanel = 0x100, kStereoPanel = 0x200, kStereoOverlay = 0xcc, kOtherOverlay = 0xdd, kStationColumn = 0x400,
                   kStationButton = 0x201, kSongArea = 0x0cc3ba9b, kSongBox = 0x297, kSongScroll = 0x299, kSongPlacement = 0x999;
constexpr uint32_t kSongTick = 0x3100, kSongName = 0x3200; // genie's own rows (+ row)
constexpr float kSongRow = 18.0f;
// Game: the free will choices shown (the other set is for houses where it can't change).
constexpr uint32_t kFreeWillShown = 0xedfa259b, kFreeWillHidden = 0xedfa25b0;
// Graphics: smooth edges, a slider with Less and More.
constexpr uint32_t kSmoothEdges = 0xecd97afe, kSmoothLess = 0x2e10c53d, kSmoothMore = 0x2e10c541;
// Graphics: UI Scale, genie's own, in the place of the Refresh Rate list
// (genie draws in a window, at the display's own rate). Its slider and
// labels are made from the Smooth Edges ones.
constexpr uint32_t kUiScaleSlider = 0x6e1d5c01, kUiSmaller = 0x6e1d5c02, kUiLarger = 0x6e1d5c03, kUiScaleText = 0x6e1d5c04;
constexpr int kUiScaleMin = 75, kUiScaleMax = 200, kUiScaleStep = 5;
// Camera: the longest video, with its up and down arrows and number.
constexpr uint32_t kVideoUp = 0x51, kVideoDown = 0x52;

constexpr const char* kSmoothEdgesName = "graphics.smoothEdges";
constexpr const char* kVideoSeconds = "camera.videoSeconds";
constexpr const char* kFreeWill = "freeWill";

const std::vector<MusicList>* g_music = nullptr;
std::function<void(const ResourceKey&)> g_preview;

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
        // The music list's ticks are songs, not choices.
        if (choices.size() >= 2 && !mutes && e.id != kFreeWillHidden && e.id != kSongBox) {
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

// A copy of `from` (without its children) under `parent`, as `id` at `area`.
ui::Element* add_copy(ui::Element& parent, const ui::Element& from, uint32_t id, ui::Rect area)
{
    auto e = std::make_unique<ui::Element>();
    e->clsid = from.clsid;
    for (const auto& [key, value] : from.properties()) e->set(key, value);
    e->id = id;
    e->set("id", std::format("0x{:08x}", id));
    e->area = area;
    e->parent = &parent;
    parent.children.push_back(std::move(e));
    return parent.children.back().get();
}

// Turns the Refresh Rate box into UI Scale: its heading renamed, its list
// hidden, and a slider between Smaller and Larger with the size beside it.
void add_ui_scale(ui::View& page)
{
    if (page.find(kUiScaleSlider)) return;
    ui::Element* box = page.find_caption("refresh rates");
    const ui::Element* smooth = page.find(kSmoothEdges);
    const ui::Element* less = page.find(kSmoothLess);
    const ui::Element* more = page.find(kSmoothMore);
    ui::Element* lighting = page.find_caption("Lighting");
    if (!box || !smooth || !less || !more || !lighting || lighting->children.empty()) return;
    const ui::Element& text = *lighting->children.front(); // a plain label
    for (auto& c : box->children) {
        if (c->clsid == "GZWinBtn") page.set_text(c.get(), "UI Scale");
        else c->set("winflag_visible", "no");
    }
    ui::Element* slider = add_copy(*box, *smooth, kUiScaleSlider, smooth->area);
    page.set_text(add_copy(*box, *less, kUiSmaller, less->area), "Smaller");
    page.set_text(add_copy(*box, *more, kUiLarger, more->area), "Larger");
    const ui::Rect bar = slider->area;
    add_copy(*box, text, kUiScaleText, {bar.x + bar.w + 6, bar.y + bar.h / 2 - 10, 60, 20});
}

int ui_scale_percent(const Config& config) { return std::clamp(value(config, kUiScale), kUiScaleMin, kUiScaleMax); }

void show_ui_scale(ui::View& page, const Config& config)
{
    add_ui_scale(page);
    const int percent = ui_scale_percent(config);
    page.set_scroll_fraction(page.find(kUiScaleSlider), static_cast<float>(percent - kUiScaleMin) / (kUiScaleMax - kUiScaleMin));
    if (const ui::Element* text = page.find(kUiScaleText)) page.set_text(text, std::format("{}%", percent));
}


// --- The Audio page's music ---

void set_visible(ui::Element* e, bool on)
{
    if (e) e->set("winflag_visible", on ? "yes" : "no");
}

uint32_t list_for_button(uint32_t button)
{
    switch (button) {
    case kBuyMusic: return music_lists::kBuy;
    case kBuildMusic: return music_lists::kBuild;
    case kNeighborhoodMusic: return music_lists::kNeighborhood;
    case kCreateAFamilyMusic: return music_lists::kCreateAFamily;
    default: return 0;
    }
}

const MusicList* music_list(uint32_t instance)
{
    if (!g_music) return nullptr;
    for (const MusicList& l : *g_music)
        if (l.instance == instance) return &l;
    return nullptr;
}

std::vector<const MusicList*> stations()
{
    std::vector<const MusicList*> out;
    if (g_music)
        for (const MusicList& l : *g_music)
            if (music_lists::is_station(l.instance)) out.push_back(&l);
    return out;
}

uint32_t hex_prop(const ui::Element& e, std::string_view key) { return e.get_hex(key, 0); }

// Makes the page's song rows and station buttons, once.
void build_music(ui::View& page)
{
    ui::Element* root = page.root();
    if (!root || root->has("genie_music")) return;
    root->set("genie_music", "1");
    set_visible(page.find(kSongPlacement), false);
    if (ui::Element* area = page.find(kSongArea)) {
        area->set("genie_home", std::format("{},{}", area->area.x, area->area.y));
        area->set("caption", "");
    }
    // The stations: the layout's one button, copied down the column.
    if (ui::Element* first = page.find(kStationButton); first && first->parent) {
        ui::Element* column = first->parent;
        const auto list = stations();
        const float top = first->area.y;
        const float step = list.empty() ? first->area.h
            : std::min(first->area.h, std::max(12.0f, (column->area.h - top) / static_cast<float>(list.size())));
        const ui::Rect area = first->area;
        for (size_t i = 0; i < list.size(); ++i) {
            ui::Element* b = i == 0 ? first : add_copy(*column, *first, kStationButton, area);
            b->area.y = top + step * static_cast<float>(i);
            b->area.h = step;
            b->set("genie_station", std::format("{:08x}", list[i]->instance));
            page.set_text(b, list[i]->name);
        }
        if (list.empty()) set_visible(first, false);
    }
    // The songs: a tick (like the mute boxes) and the name, a row each.
    ui::Element* box = page.find(kSongBox);
    const ui::Element* tick = page.find(kMuteVoicesBox);
    const ui::Element* name = page.find(kStationButton);
    if (!box || !tick || !name) return;
    const int rows = std::max(1, static_cast<int>(box->area.h / kSongRow));
    for (int i = 0; i < rows; ++i) {
        const float y = static_cast<float>(i) * kSongRow;
        ui::Element* t = add_copy(*box, *tick, kSongTick + static_cast<uint32_t>(i),
            {2, y + (kSongRow - tick->area.h) / 2, tick->area.w, tick->area.h});
        t->set("tiptext", "");
        t->set("tips", "no");
        const float x = 2 + tick->area.w + 4;
        ui::Element* label = add_copy(*box, *name, kSongName + static_cast<uint32_t>(i), {x, y, std::max(10.0f, box->area.w - x), kSongRow});
        for (const char* k : {"image", "genie_station"}) label->set(k, "");
        label->set("style", "standard");
        label->set("fill", "no");
        label->set("gutters", "(2,0,2,0)");
        label->set("btnclicksnd", std::string(tick->get("btnclicksnd").value_or("")));
    }
}

// The list being shown: a station, or a screen's music.
uint32_t shown_list(ui::View& page)
{
    const ui::Element* root = page.root();
    return root ? hex_prop(*root, "genie_list") : 0;
}

void show_songs(ui::View& page, const Config& config)
{
    if (!page.find(kSongBox)) return;
    const uint32_t list_id = shown_list(page);
    const MusicList* list = music_list(list_id);
    const size_t count = list ? list->tracks.size() : 0;
    int rows = 0;
    while (page.find(kSongTick + static_cast<uint32_t>(rows))) ++rows;
    const ui::Element* bar = page.find(kSongScroll);
    const size_t extra = count > static_cast<size_t>(rows) ? count - static_cast<size_t>(rows) : 0;
    const size_t first = bar ? static_cast<size_t>(std::lround(page.scroll_fraction(*bar) * static_cast<float>(extra))) : 0;
    for (int i = 0; i < rows; ++i) {
        ui::Element* tick = page.find(kSongTick + static_cast<uint32_t>(i));
        ui::Element* name = page.find(kSongName + static_cast<uint32_t>(i));
        const size_t at = first + static_cast<size_t>(i);
        const bool used = at < count;
        set_visible(tick, used);
        set_visible(name, used);
        if (!used || !tick || !name) continue;
        const MusicTrack& t = list->tracks[at];
        tick->set("genie_track", std::format("{}", at));
        name->set("genie_track", std::format("{}", at));
        page.set_text(name, t.title);
        page.set_latched(tick, track_enabled(config, list_id, t.key));
    }
}

// Shows one button's music (the stereo's: its picked station's).
void show_music(ui::View& page, uint32_t button, const Config& config)
{
    ui::Element* root = page.root();
    if (!root) return;
    const bool stereo = button == kStereoMusic;
    for (uint32_t id : {kStereoMusic, kBuyMusic, kBuildMusic, kNeighborhoodMusic, kCreateAFamilyMusic})
        page.set_latched(page.find(id), id == button);
    root->set("genie_music_button", std::format("{:08x}", button));
    set_visible(page.find(kStereoPanel), stereo);
    set_visible(page.find(kStereoOverlay), stereo);
    set_visible(page.find(kStationColumn), stereo);
    set_visible(page.find(kOtherPanel), !stereo);
    set_visible(page.find(kOtherOverlay), !stereo);
    if (ui::Element* area = page.find(kSongArea)) {
        const ui::Element* place = page.find(kSongPlacement);
        float hx = area->area.x, hy = area->area.y;
        if (auto home = area->get("genie_home")) std::sscanf(std::string(*home).c_str(), "%f,%f", &hx, &hy);
        area->area.x = stereo || !place ? hx : place->area.x;
        area->area.y = stereo || !place ? hy : place->area.y;
    }
    uint32_t list = list_for_button(button);
    if (stereo) {
        // The station picked last, else the first.
        list = hex_prop(*root, "genie_station");
        const auto all = stations();
        if (!music_list(list) && !all.empty()) list = all.front()->instance;
        root->set("genie_station", std::format("{:08x}", list));
        std::function<void(ui::Element&)> latch = [&](ui::Element& e) {
            if (e.id == kStationButton && e.has("genie_station")) page.set_latched(&e, hex_prop(e, "genie_station") == list);
            for (auto& c : e.children) latch(*c);
        };
        latch(*root);
    }
    root->set("genie_list", std::format("{:08x}", list));
    page.set_scroll_fraction(page.find(kSongScroll), 0.0f);
    show_songs(page, config);
}

// A click among the music: returns whether it was one, and sets `changed`
// when a setting changed.
bool click_music(ui::View& page, const ui::Element& b, Config& config, bool& changed)
{
    changed = false;
    ui::Element* root = page.root();
    if (!root) return false;
    if (b.id == kStereoMusic || list_for_button(b.id)) {
        show_music(page, b.id, config);
        return true;
    }
    if (b.id == kStationButton && b.has("genie_station")) {
        root->set("genie_station", std::format("{:08x}", hex_prop(b, "genie_station")));
        show_music(page, kStereoMusic, config);
        return true;
    }
    if (b.id == kSongScroll) {
        show_songs(page, config);
        return true;
    }
    const bool tick = b.id >= kSongTick && b.id < kSongTick + 0x100;
    const bool name = b.id >= kSongName && b.id < kSongName + 0x100;
    if (!tick && !name) return false;
    const MusicList* list = music_list(shown_list(page));
    const int at = std::atoi(std::string(b.get("genie_track").value_or("-1")).c_str());
    if (!list || at < 0 || static_cast<size_t>(at) >= list->tracks.size()) return true;
    const MusicTrack& t = list->tracks[static_cast<size_t>(at)];
    if (name) {
        log::info("Playing {} ({})", t.title, list->name);
        if (g_preview) g_preview(t.key);
        return true;
    }
    const std::string setting = music_track_setting(list->instance, t.key);
    const bool on = !track_enabled(config, list->instance, t.key);
    if (on) config.options.erase(setting);
    else config.options[setting] = 0;
    page.set_latched(&b, on);
    log::info("{} ({}) turned {}", t.title, list->name, on ? "on" : "off");
    changed = true;
    return true;
}

} // namespace

void attach(ui::View& panel, float panel_x, float panel_y, ui::View* page, float& page_x, float& page_y)
{
    ui::Element* end = panel.find(0x0000a100);
    if (end) end->set("winflag_visible", page ? "no" : "yes");
    // The page's block covers the panel's page buttons; only Back (0xa250,
    // shown by the panel's owner) stays over it.
    if (ui::Element* buttons = panel.find(0x0000a240)) buttons->set("winflag_visible", page ? "no" : "yes");
    if (!page) return;
    // The page's background: its biggest picture (the root can be a row
    // taller or shorter than it).
    float page_bottom = page->height();
    if (ui::Element* root = page->root()) {
        const ui::Element* biggest = nullptr;
        for (auto& c : root->children) {
            if (c->get_image("image") && (!biggest || c->area.w * c->area.h > biggest->area.w * biggest->area.h)) biggest = c.get();
        }
        if (biggest) page_bottom = biggest->area.y + biggest->area.h;
    }
    const float x = end ? end->area.x : 0, bottom = end ? end->area.y + end->area.h : panel.height();
    page_x = panel_x + x;
    page_y = panel_y + bottom - page_bottom;
    page->set_offset(page_x, page_y);
}
float ui_scale(const Config& config) { return static_cast<float>(ui_scale_percent(config)) / 100.0f; }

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

void set_music(const std::vector<MusicList>* lists, std::function<void(const ResourceKey&)> preview)
{
    g_music = lists;
    g_preview = std::move(preview);
}

bool track_enabled(const Config& config, uint32_t list, const ResourceKey& track)
{
    return config.option(music_track_setting(list, track), 1) != 0;
}

int audio_quality(const Config& config)
{
    const int v = value(config, kAudioQuality);
    // Saved as a percentage before the slider had its three steps.
    if (v > 3) return 1 + static_cast<int>(std::lround(std::clamp(v, 0, 100) / 50.0));
    return std::clamp(v, 1, 3);
}

int default_value(const std::string& name)
{
    // As a new install of the game starts.
    static const std::map<std::string, int> defaults = {
        {"graphics.Shadows", 2}, {"graphics.Lighting", 2}, {"graphics.Graphic Effects", 2}, {"graphics.Sim/Object Detail", 1},
        {"graphics.Texture Detail", 2}, {"graphics.Reflections", 1}, {"graphics.UI Transparency", 1}, {"graphics.Square pixels", 0},
        {"graphics.Object Hiding", 1}, {kSmoothEdgesName, 0}, {kUiScale, 100},
        {"quickTips", 1}, {"edgeScrolling", 1}, {"allowCustomContent", 1}, {"autoLogin", 0}, {"simInBackground", 0},
        {"rotateCameraSims1Mode", 0}, {kFreeWill, 1},
        {"camera.PIP", 0}, {"camera.Special Event Cam", 0}, {"camera.Neighborhood Camera Drift", 0}, {"camera.Snapshot size", 1},
        {"camera.Snapshot Picture Quality", 2}, {"camera.video size", 1}, {"camera.Video Sound Capture", 0},
        {"camera.Video quality", 1}, {kVideoSeconds, 30},
        {kAudioQuality, 3},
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
        page.set_scroll_value(page.find(kQualitySlider), static_cast<float>(audio_quality(config)));
        for (uint32_t id : {kMuteVoicesBox, kMuteEffectsBox, kMuteMusicBox, kMuteAmbienceBox}) {
            page.set_latched(page.find(id), value(config, mute_for(id)) != 0);
        }
        build_music(page);
        {
            const ui::Element* root = page.root();
            const uint32_t button = root ? hex_prop(*root, "genie_music_button") : 0;
            show_music(page, button ? button : kStereoMusic, config);
        }
        break;
    }
    case kGamePage:
        if (ui::Element* hidden = page.find(kFreeWillHidden)) hidden->set("winflag_visible", "no");
        break;
    case kGraphicsPage:
        page.set_scroll_fraction(page.find(kSmoothEdges), static_cast<float>(value(config, kSmoothEdgesName)) / 100.0f);
        show_ui_scale(page, config);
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
            // Every song back on.
            std::erase_if(config.options, [](const auto& o) { return o.first.starts_with("audio.music."); });
        }
        if (page_id == kGraphicsPage) {
            config.options.erase(kSmoothEdgesName);
            config.options.erase(kUiScale);
        }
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
            // Low, Medium or High: the thumb settles on the nearest.
            const int level = std::clamp(static_cast<int>(std::lround(page.scroll_value(b))), 1, 3);
            page.set_scroll_value(&b, static_cast<float>(level));
            const bool changed = level != audio_quality(config);
            config.options[kAudioQuality] = level;
            log::info("Audio quality set to {}", level == 1 ? "low" : level == 2 ? "medium" : "high");
            return changed;
        }
        if (bool changed = false; click_music(page, b, config, changed)) return changed;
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
        // UI Scale: dragged (taking effect when let go) or a step at a time.
        if (const ui::Element* scale = page.find(kUiScaleSlider); scale && (&b == scale || b.id == kUiSmaller || b.id == kUiLarger)) {
            int percent = ui_scale_percent(config);
            if (b.id == kUiSmaller) percent -= kUiScaleStep;
            else if (b.id == kUiLarger) percent += kUiScaleStep;
            else {
                const float at = kUiScaleMin + page.scroll_fraction(*scale) * (kUiScaleMax - kUiScaleMin);
                percent = static_cast<int>(std::lround(at / kUiScaleStep)) * kUiScaleStep;
            }
            percent = std::clamp(percent, kUiScaleMin, kUiScaleMax);
            const bool changed = percent != ui_scale_percent(config);
            config.options[kUiScale] = percent;
            show_ui_scale(page, config);
            log::info("UI scale set to {}%", percent);
            return changed;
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

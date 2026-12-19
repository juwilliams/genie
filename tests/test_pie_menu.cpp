#include "test_framework.h"

#include "app/pie_menu.h"

#include <cmath>
#include <string>
#include <vector>

using namespace genie;

namespace {

bool overlaps(const PieSlot& a, const PieSlot& b)
{
    return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
}

} // namespace

TEST_CASE("pie menu names with Group.../Name go into submenus")
{
    const std::vector<std::string> names = {"\x01" "Flirt.../Caress", "Talk", "Flirt.../Charm", "Give Gift.../", "Hug.../Friendly"};
    const std::vector<bool> off = {false, false, true, false, true};
    const PieNode root = build_pie_tree(names, off);
    CHECK(root.children.size() == 4);
    CHECK(root.children[0].label == "Flirt...");
    CHECK(root.children[0].entry == -1);
    CHECK(root.children[0].children.size() == 2);
    CHECK(root.children[0].children[0].label == "Caress");
    CHECK(root.children[0].children[0].entry == 0);
    CHECK(root.children[0].children[1].disabled);
    CHECK(!root.children[0].disabled); // one of its entries is offered
    CHECK(root.children[1].label == "Talk");
    CHECK(root.children[1].entry == 1);
    // "Give Gift.../" is a button of its own.
    CHECK(root.children[2].label == "Give Gift...");
    CHECK(root.children[2].entry == 3);
    CHECK(root.children[2].children.empty());
    // A group whose every entry was turned down is dimmed.
    CHECK(root.children[3].disabled);
}

TEST_CASE("pie menus past twelve buttons put the rest under More..., first")
{
    std::vector<std::string> names;
    for (int i = 0; i < 16; ++i) names.push_back("Item " + std::to_string(i));
    const PieNode root = build_pie_tree(names, {});
    CHECK(root.children.size() == pie_constants::kMaxItems);
    CHECK(root.children[0].label == "More...");
    CHECK(root.children[0].children.size() == 5);
    CHECK(root.children[0].children[0].entry == 11);
    CHECK(root.children[1].entry == 0);
}

TEST_CASE("pie menu buttons go round the head from the top, clockwise, without overlapping")
{
    float cx = 500, cy = 400;
    const std::vector<float> widths(12, 80.0f);
    const auto slots = layout_pie(cx, cy, widths, 16, 1024, 768, 92);
    CHECK(slots.size() == 12);
    CHECK(cx == 500 && cy == 400); // room enough: not moved
    CHECK(slots[0].cap == PieCap::Top);
    CHECK(std::abs(slots[0].nub_x - cx) < 1 && slots[0].nub_y < cy);
    CHECK(slots[6].cap == PieCap::Bottom);
    CHECK(slots[3].cap == PieCap::Right && slots[3].x > cx);
    CHECK(slots[9].cap == PieCap::Left && slots[9].x + slots[9].w < cx);
    CHECK(slots[1].cap == PieCap::UpRight);
    CHECK(slots[11].cap == PieCap::UpLeft);
    // The rings sit at least the game's item radius from the head.
    for (const PieSlot& s : slots) {
        CHECK(std::hypot(s.nub_x - cx, s.nub_y - cy) >= pie_constants::kItemRadius - 0.5f);
    }
    for (size_t i = 0; i < slots.size(); ++i) {
        for (size_t j = i + 1; j < slots.size(); ++j) CHECK(!overlaps(slots[i], slots[j]));
    }
}

TEST_CASE("a pie menu near the edge of the screen moves to fit, head and all")
{
    float cx = 10, cy = 5;
    const auto slots = layout_pie(cx, cy, {60, 60, 60, 60}, 16, 800, 600, 92);
    CHECK(cx >= 92 && cy >= 92);
    for (const PieSlot& s : slots) {
        CHECK(s.x >= 0 && s.y >= 0);
        CHECK(s.x + s.w <= 800 && s.y + s.h <= 600);
    }
    float rx = 790, ry = 595;
    const auto right = layout_pie(rx, ry, {60, 60, 60, 60}, 16, 800, 600, 92);
    for (const PieSlot& s : right) CHECK(s.x + s.w <= 800 && s.y + s.h <= 600);
}

TEST_CASE("one pie menu button sits above the head")
{
    float cx = 400, cy = 300;
    const auto slots = layout_pie(cx, cy, {40}, 16, 800, 600, 92);
    CHECK(slots.size() == 1);
    CHECK(slots[0].cap == PieCap::Top);
    CHECK(slots[0].y + slots[0].h < cy);
    CHECK(std::abs(slots[0].x + slots[0].w / 2 - cx) < 2);
}

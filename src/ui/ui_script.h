#pragma once

#include "content/resource_key.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace genie::ui {

struct Rect {
    float x = 0, y = 0, w = 0, h = 0;
    bool contains(float px, float py) const { return px >= x && py >= y && px < x + w && py < y + h; }
};

struct Color {
    uint8_t r = 0, g = 0, b = 0, a = 255;
};

// Reference to a string in a STR# table: (group, instance, index).
struct StringRef {
    ResourceKey table;
    uint32_t index = 0; // zero-based
};

// One <LEGACY ...> element from a UI script, with its children.
class Element {
public:
    std::string clsid;
    uint32_t id = 0;
    Rect area; // relative to parent, x/y/w/h
    std::vector<std::unique_ptr<Element>> children;
    Element* parent = nullptr;

    bool has(std::string_view key) const;
    std::optional<std::string_view> get(std::string_view key) const;
    bool get_bool(std::string_view key, bool fallback = false) const;
    uint32_t get_hex(std::string_view key, uint32_t fallback = 0) const;
    std::vector<float> get_numbers(std::string_view key) const;
    std::optional<Color> get_color(std::string_view key) const;
    std::optional<Rect> get_rect(std::string_view key) const; // (x1,y1,x2,y2) -> x/y/w/h
    std::optional<ResourceKey> get_image(std::string_view key) const;
    std::optional<StringRef> get_string_ref(std::string_view key) const;

    const std::unordered_map<std::string, std::string>& properties() const { return m_props; }
    void set(std::string key, std::string value) { m_props[std::move(key)] = std::move(value); }

    // Depth-first search by id.
    Element* find(uint32_t id);

private:
    std::unordered_map<std::string, std::string> m_props;
};

// Parsed UI script (type 0x00000000 resources).
struct Script {
    std::vector<std::unique_ptr<Element>> roots;
    size_t element_count = 0;

    Element* find(uint32_t id);

    static std::optional<Script> parse(std::string_view text, std::string& error);
};

// Parses `key=value key2="quoted value" ...` into a map. Exposed for tests.
std::unordered_map<std::string, std::string> parse_properties(std::string_view text);

} // namespace genie::ui

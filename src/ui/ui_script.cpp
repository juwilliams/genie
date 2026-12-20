#include "ui/ui_script.h"

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <format>

namespace genie::ui {
namespace {

std::string_view trim(std::string_view s)
{
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) s.remove_suffix(1);
    return s;
}

// Splits "(a,b,c)" or "{a,b}" into trimmed parts.
std::vector<std::string_view> split_list(std::string_view v)
{
    v = trim(v);
    if (!v.empty() && (v.front() == '(' || v.front() == '{')) v.remove_prefix(1);
    if (!v.empty() && (v.back() == ')' || v.back() == '}')) v.remove_suffix(1);
    std::vector<std::string_view> out;
    while (true) {
        const size_t comma = v.find(',');
        out.push_back(trim(v.substr(0, comma)));
        if (comma == std::string_view::npos) break;
        v.remove_prefix(comma + 1);
    }
    return out;
}

std::optional<uint32_t> parse_hex(std::string_view s)
{
    s = trim(s);
    if (s.starts_with("0x") || s.starts_with("0X")) s.remove_prefix(2);
    if (s.empty()) return std::nullopt;
    uint32_t v = 0;
    auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), v, 16);
    if (ec != std::errc() || p != s.data() + s.size()) return std::nullopt;
    return v;
}

// Splits on newlines that are not inside double quotes.
std::vector<std::string_view> split_lines(std::string_view text)
{
    std::vector<std::string_view> lines;
    bool in_string = false;
    size_t start = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '"') in_string = !in_string;
        else if (text[i] == '\n' && !in_string) {
            lines.push_back(text.substr(start, i - start));
            start = i + 1;
        }
    }
    lines.push_back(text.substr(start));
    return lines;
}

Element* find_in(std::vector<std::unique_ptr<Element>>& list, uint32_t id)
{
    for (auto& e : list) {
        if (auto* f = e->find(id)) return f;
    }
    return nullptr;
}

} // namespace

std::unordered_map<std::string, std::string> parse_properties(std::string_view s)
{
    std::unordered_map<std::string, std::string> props;
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && s[i] == ' ') ++i;
        const size_t key_start = i;
        while (i < s.size() && s[i] != '=' && s[i] != ' ') ++i;
        std::string key(s.substr(key_start, i - key_start));
        if (i >= s.size() || s[i] != '=') {
            // Bare word with no value; ignore.
            continue;
        }
        ++i; // '='
        std::string value;
        if (i < s.size() && s[i] == '"') {
            const size_t end = s.find('"', i + 1);
            value = std::string(s.substr(i + 1, (end == std::string_view::npos ? s.size() : end) - i - 1));
            i = end == std::string_view::npos ? s.size() : end + 1;
        } else {
            // Unquoted: runs until a space outside () / {}.
            int depth = 0;
            const size_t vstart = i;
            while (i < s.size() && (s[i] != ' ' || depth > 0)) {
                if (s[i] == '(' || s[i] == '{') ++depth;
                else if ((s[i] == ')' || s[i] == '}') && depth > 0) --depth;
                ++i;
            }
            value = std::string(s.substr(vstart, i - vstart));
        }
        if (!key.empty()) props[std::move(key)] = std::move(value);
    }
    return props;
}

bool Element::has(std::string_view key) const { return m_props.contains(std::string(key)); }

std::optional<std::string_view> Element::get(std::string_view key) const
{
    auto it = m_props.find(std::string(key));
    if (it == m_props.end()) return std::nullopt;
    return std::string_view(it->second);
}

bool Element::get_bool(std::string_view key, bool fallback) const
{
    auto v = get(key);
    if (!v) return fallback;
    return *v == "yes" || *v == "true" || *v == "1";
}

uint32_t Element::get_hex(std::string_view key, uint32_t fallback) const
{
    auto v = get(key);
    if (!v) return fallback;
    return parse_hex(*v).value_or(fallback);
}

std::vector<float> Element::get_numbers(std::string_view key) const
{
    std::vector<float> out;
    auto v = get(key);
    if (!v) return out;
    for (auto part : split_list(*v)) {
        out.push_back(std::strtof(std::string(part).c_str(), nullptr));
    }
    return out;
}

std::optional<Color> Element::get_color(std::string_view key) const
{
    auto n = get_numbers(key);
    if (n.size() < 3) return std::nullopt;
    auto c8 = [](float f) { return static_cast<uint8_t>(std::clamp(f, 0.0f, 255.0f)); };
    return Color{c8(n[0]), c8(n[1]), c8(n[2]), n.size() >= 4 ? c8(n[3]) : uint8_t{255}};
}

std::optional<Rect> Element::get_rect(std::string_view key) const
{
    auto n = get_numbers(key);
    if (n.size() < 4) return std::nullopt;
    return Rect{n[0], n[1], n[2] - n[0], n[3] - n[1]};
}

std::optional<ResourceKey> Element::get_image(std::string_view key) const
{
    auto v = get(key);
    if (!v) return std::nullopt;
    auto parts = split_list(*v);
    if (parts.size() < 2) return std::nullopt;
    // {group,instance}, or with the type first: {type,group,instance} (the
    // scroll bars' container and thumb pictures are written that way).
    const size_t at = parts.size() >= 3 ? 1 : 0;
    auto g = parse_hex(parts[at]);
    auto i = parse_hex(parts[at + 1]);
    if (!g || !i || (*g == 0 && *i == 0)) return std::nullopt;
    uint32_t type = type_ids::Image;
    if (at == 1) {
        if (auto t = parse_hex(parts[0])) type = *t;
    }
    return ResourceKey{type, *g, *i, 0};
}

std::optional<StringRef> Element::get_string_ref(std::string_view key) const
{
    // Format: (group,IIIINNNN) where IIII is the STR# instance and NNNN the 1-based index.
    auto v = get(key);
    if (!v) return std::nullopt;
    auto parts = split_list(*v);
    if (parts.size() < 2) return std::nullopt;
    auto group = parse_hex(parts[0]);
    std::string_view id = parts[1];
    if (id.starts_with("0x") || id.starts_with("0X")) id.remove_prefix(2);
    if (!group || id.size() < 5) return std::nullopt;
    auto instance = parse_hex(id.substr(0, id.size() - 4));
    auto index = parse_hex(id.substr(id.size() - 4));
    if (!instance || !index || *index == 0) return std::nullopt;
    return StringRef{ResourceKey{type_ids::TextList, *group, *instance, 0}, *index - 1};
}

Element* Element::find(uint32_t target)
{
    if (id == target) return this;
    return find_in(children, target);
}

Element* Script::find(uint32_t id) { return find_in(roots, id); }

std::optional<Script> Script::parse(std::string_view text, std::string& error)
{
    Script script;
    Element* current_parent = nullptr;
    Element* last = nullptr;
    size_t line_no = 0;

    for (auto raw : split_lines(text)) {
        ++line_no;
        auto line = trim(raw);
        if (line.empty() || line.front() == '#') continue;
        if (line.front() != '<' || line.back() != '>') {
            error = std::format("line {}: expected <TAG ...>", line_no);
            return std::nullopt;
        }
        line = trim(line.substr(1, line.size() - 2));
        const size_t sp = line.find(' ');
        const std::string_view tag = line.substr(0, sp);
        const std::string_view rest = sp == std::string_view::npos ? std::string_view{} : line.substr(sp + 1);

        if (tag == "CHILDREN") {
            if (!last) {
                error = std::format("line {}: CHILDREN with no preceding element", line_no);
                return std::nullopt;
            }
            current_parent = last;
            continue;
        }
        if (tag == "/CHILDREN") {
            if (!current_parent) {
                error = std::format("line {}: unbalanced /CHILDREN", line_no);
                return std::nullopt;
            }
            last = current_parent;
            current_parent = current_parent->parent;
            continue;
        }
        if (tag != "LEGACY") {
            continue; // Unknown tags are skipped.
        }

        auto el = std::make_unique<Element>();
        for (auto& [k, v] : parse_properties(rest)) el->set(k, v);
        el->clsid = std::string(el->get("clsid").value_or(""));
        el->id = el->get_hex("id");
        el->area = el->get_rect("area").value_or(Rect{});
        el->parent = current_parent;
        last = el.get();
        (current_parent ? current_parent->children : script.roots).push_back(std::move(el));
        ++script.element_count;
    }
    if (current_parent) {
        error = "unterminated CHILDREN block";
        return std::nullopt;
    }
    return script;
}

} // namespace genie::ui

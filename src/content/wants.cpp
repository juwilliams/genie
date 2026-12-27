#include "content/wants.h"

#include "content/property_set.h"
#include "core/log.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <iterator>
#include <memory>
#include <span>

namespace genie {
namespace {

constexpr uint32_t kWantType = 0xED7D7B4D;     // XWNT: a want's definition
constexpr uint32_t kWantTreeType = 0x6D814AFE; // a want tree
// The tuning: a UI-script-typed XML file in WantTuning.package.
constexpr ResourceKey kTuning{0x00000000, 0xCDA53B6F, 0x2D7EE26B, 0};

// Just enough XML for the wants' files: elements, attributes and text.
struct XmlNode {
    std::string name;
    std::vector<std::pair<std::string, std::string>> attributes;
    std::string text;
    std::vector<std::unique_ptr<XmlNode>> children;

    std::string_view attr(std::string_view key) const
    {
        for (const auto& [k, v] : attributes) {
            if (k == key) return v;
        }
        return {};
    }
    const XmlNode* child(std::string_view tag) const
    {
        for (const auto& c : children) {
            if (c->name == tag) return c.get();
        }
        return nullptr;
    }
};

std::string unescape(std::string_view s)
{
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '&') {
            const size_t end = s.find(';', i);
            if (end != std::string_view::npos && end - i <= 6) {
                const std::string_view e = s.substr(i + 1, end - i - 1);
                const char c = e == "amp" ? '&' : e == "lt" ? '<' : e == "gt" ? '>' : e == "quot" ? '"' : e == "apos" ? '\'' : 0;
                if (c) {
                    out.push_back(c);
                    i = end;
                    continue;
                }
            }
        }
        out.push_back(s[i]);
    }
    return out;
}

std::unique_ptr<XmlNode> parse_xml(std::string_view s, std::string& error)
{
    auto root = std::make_unique<XmlNode>();
    std::vector<XmlNode*> open{root.get()};
    size_t i = 0;
    while (i < s.size()) {
        const size_t lt = s.find('<', i);
        if (lt == std::string_view::npos) break;
        if (lt > i) open.back()->text += unescape(s.substr(i, lt - i));
        if (s.compare(lt, 4, "<!--") == 0) {
            const size_t end = s.find("-->", lt);
            i = end == std::string_view::npos ? s.size() : end + 3;
            continue;
        }
        if (s.compare(lt, 2, "<?") == 0 || s.compare(lt, 2, "<!") == 0) {
            const size_t end = s.find('>', lt);
            i = end == std::string_view::npos ? s.size() : end + 1;
            continue;
        }
        const size_t gt = s.find('>', lt);
        if (gt == std::string_view::npos) {
            error = "unterminated tag";
            return nullptr;
        }
        std::string_view tag = s.substr(lt + 1, gt - lt - 1);
        i = gt + 1;
        if (!tag.empty() && tag.front() == '/') {
            if (open.size() > 1) open.pop_back();
            continue;
        }
        const bool self_closing = !tag.empty() && tag.back() == '/';
        if (self_closing) tag.remove_suffix(1);
        auto node = std::make_unique<XmlNode>();
        size_t p = 0;
        while (p < tag.size() && !std::isspace(static_cast<unsigned char>(tag[p]))) ++p;
        node->name = std::string(tag.substr(0, p));
        // Attributes: key="value".
        while (p < tag.size()) {
            while (p < tag.size() && std::isspace(static_cast<unsigned char>(tag[p]))) ++p;
            const size_t eq = tag.find('=', p);
            if (eq == std::string_view::npos) break;
            std::string key(tag.substr(p, eq - p));
            while (!key.empty() && std::isspace(static_cast<unsigned char>(key.back()))) key.pop_back();
            size_t q = eq + 1;
            while (q < tag.size() && std::isspace(static_cast<unsigned char>(tag[q]))) ++q;
            if (q >= tag.size()) break;
            const char quote = tag[q];
            if (quote != '"' && quote != '\'') break;
            const size_t close = tag.find(quote, q + 1);
            if (close == std::string_view::npos) break;
            node->attributes.emplace_back(std::move(key), unescape(tag.substr(q + 1, close - q - 1)));
            p = close + 1;
        }
        XmlNode* raw = node.get();
        open.back()->children.push_back(std::move(node));
        if (!self_closing) open.push_back(raw);
    }
    return root;
}

std::string trim(std::string_view s)
{
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return std::string(s);
}

// Decimal or 0x hex, signed or not.
int64_t number(std::string_view s, int64_t fallback = 0)
{
    std::string t = trim(s);
    if (t.empty()) return fallback;
    bool negative = false;
    std::string_view v = t;
    if (v.front() == '-') {
        negative = true;
        v.remove_prefix(1);
    }
    int base = 10;
    if (v.size() > 2 && v[0] == '0' && (v[1] == 'x' || v[1] == 'X')) {
        base = 16;
        v.remove_prefix(2);
    }
    uint64_t out = 0;
    const auto r = std::from_chars(v.data(), v.data() + v.size(), out, base);
    if (r.ec != std::errc{}) return fallback;
    return negative ? -static_cast<int64_t>(out) : static_cast<int64_t>(out);
}

bool truth(std::string_view s) { return trim(s) == "True" || trim(s) == "true"; }

// A <cGZPropertySetString> block's values by key.
std::unordered_map<std::string, std::string> properties(const XmlNode* set)
{
    std::unordered_map<std::string, std::string> out;
    if (!set) return out;
    for (const auto& c : set->children) {
        const std::string_view key = c->attr("key");
        if (!key.empty()) out[std::string(key)] = trim(c->text);
    }
    return out;
}

uint32_t list_bit(std::string_view ad, std::string_view value)
{
    if (ad == "age") {
        constexpr std::pair<std::string_view, uint32_t> kAges[] = {{"Baby", want_age::Baby}, {"Toddler", want_age::Toddler},
            {"Child", want_age::Child}, {"Teen", want_age::Teen}, {"Adult", want_age::Adult}, {"Elder", want_age::Elder}};
        for (const auto& [n, b] : kAges) {
            if (n == value) return b;
        }
    } else if (ad == "aspiration") {
        constexpr std::pair<std::string_view, uint32_t> kAsp[] = {{"Romance", want_aspiration::Romance},
            {"Family", want_aspiration::Family}, {"Fortune", want_aspiration::Fortune}, {"Popularity", want_aspiration::Popularity},
            {"Knowledge", want_aspiration::Knowledge}, {"GrowUp", want_aspiration::GrowUp}};
        for (const auto& [n, b] : kAsp) {
            if (n == value) return b;
        }
    } else if (ad == "personality") {
        constexpr std::pair<std::string_view, uint32_t> kTraits[] = {{"Mean", want_trait::Mean}, {"Nice", want_trait::Nice},
            {"Sloppy", want_trait::Sloppy}, {"Neat", want_trait::Neat}, {"Shy", want_trait::Shy}, {"Outgoing", want_trait::Outgoing},
            {"Lazy", want_trait::Lazy}, {"Active", want_trait::Active}, {"Playful", want_trait::Playful},
            {"Serious", want_trait::Serious}};
        for (const auto& [n, b] : kTraits) {
            if (n == value) return b;
        }
    }
    return 0;
}

void read_node(const XmlNode& x, uint32_t tree, int parent, std::vector<WantNode>& nodes)
{
    const auto p = properties(x.child("cGZPropertySetString"));
    auto get = [&](const char* key) -> std::string_view {
        auto it = p.find(key);
        return it == p.end() ? std::string_view{} : std::string_view(it->second);
    };
    WantNode n;
    n.want = static_cast<uint32_t>(number(get("wantId")));
    n.tree = tree;
    n.parent = parent;
    n.visible = truth(get("visible"));
    n.lifetime = static_cast<int>(number(get("lifetime")));
    n.regenerate = truth(get("regeneration"));
    if (!get("scoreOverride").empty()) n.score_override = static_cast<int>(number(get("scoreOverride")));
    n.object_field = static_cast<uint32_t>(number(get("objectField")));
    n.integer_field = static_cast<uint32_t>(number(get("integerField")));
    n.inherit_subject = truth(get("inheritSubject"));
    n.min_score = static_cast<int>(number(get("minScore"), 0));
    n.max_score = static_cast<int>(number(get("maxScore"), 100));
    for (const auto& c : x.children) {
        if (c->name != "ads") continue;
        const std::string_view key = c->attr("key");
        WantAd ad;
        ad.weight = static_cast<int>(number(c->attr("weight")));
        ad.required = truth(c->attr("superZero"));
        for (const auto& v : c->children) {
            if (v->name == "bool" && truth(v->attr("value"))) ad.mask |= list_bit(key, v->attr("key"));
            if (v->name == "range") {
                ad.min = static_cast<int>(number(v->attr("min"), -100));
                ad.max = static_cast<int>(number(v->attr("max"), 100));
            }
        }
        if (key == "age") n.age = ad;
        else if (key == "aspiration") n.aspiration = ad;
        else if (key == "personality") n.personality = ad;
        else if (key == "aspirationScore") n.aspiration_score = ad;
        else if (key == "relationship") n.relationship = ad;
        else if (key == "mood") n.mood = ad;
    }
    const int index = static_cast<int>(nodes.size());
    nodes.push_back(std::move(n));
    if (parent >= 0) nodes[static_cast<size_t>(parent)].children.push_back(index);
    if (const XmlNode* kids = x.child("children")) {
        for (const auto& c : kids->children) {
            if (c->name == "wantNode") read_node(*c, tree, index, nodes);
        }
    }
}

const XmlNode* find_element(const XmlNode& n, std::string_view name)
{
    if (n.name == name) return &n;
    for (const auto& c : n.children) {
        if (const XmlNode* f = find_element(*c, name)) return f;
    }
    return nullptr;
}

} // namespace

uint32_t want_age::from_letter(char age)
{
    switch (age) {
    case 'b': return Baby;
    case 'p': return Toddler;
    case 'c': return Child;
    case 't': return Teen;
    case 'a': return Adult;
    case 'e': return Elder;
    default: return 0;
    }
}

uint32_t want_age::from_stage(int stage)
{
    switch (stage) {
    case 1: return Baby;
    case 2: return Toddler;
    case 3: return Child;
    case 16: return Teen;
    case 19: return Adult;
    case 51: return Elder;
    default: return 0;
    }
}

std::optional<WantDefinition> WantLibrary::parse_definition(std::string_view xml, std::string& error)
{
    auto doc = parse_xml(xml, error);
    const XmlNode* set = doc ? find_element(*doc, "cGZPropertySetString") : nullptr;
    if (!set) {
        if (error.empty()) error = "no property set";
        return std::nullopt;
    }
    const auto p = properties(set);
    auto get = [&](const char* key) -> std::string_view {
        auto it = p.find(key);
        return it == p.end() ? std::string_view{} : std::string_view(it->second);
    };
    WantDefinition d;
    d.guid = static_cast<uint32_t>(number(get("id")));
    if (!d.guid) {
        error = "a want without an id";
        return std::nullopt;
    }
    d.name = trim(get("nodeText"));
    d.folder = trim(get("folder"));
    const std::string_view level = get("level");
    d.level = level == "Power" ? WantDefinition::Level::Power : level == "Memorable" ? WantDefinition::Level::Memorable
                                                                                     : WantDefinition::Level::Transitory;
    d.score = static_cast<int>(number(get("score")));
    d.primary_icon = static_cast<uint32_t>(number(get("primaryIcon")));
    d.secondary_icon = static_cast<uint32_t>(number(get("secondaryIcon")));
    d.string_set = static_cast<uint32_t>(number(get("stringSet")));
    const std::string_view subject = get("objectType");
    d.subject = subject == "Sim"      ? WantDefinition::Subject::Sim
        : subject == "Guid"           ? WantDefinition::Subject::Guid
        : subject == "Skill"          ? WantDefinition::Subject::Skill
        : subject == "Career"         ? WantDefinition::Subject::Career
        : subject == "Category"       ? WantDefinition::Subject::Category
                                      : WantDefinition::Subject::None;
    d.has_number = get("integerType") == "Number";
    d.multiplier = static_cast<int>(number(get("integerMultiplier"), 1));
    const std::string_view op = get("integerOperator");
    d.compare = op == "Equals"                   ? WantDefinition::Compare::Equals
        : op == "Greater_Then_Or_Equals"         ? WantDefinition::Compare::AtLeast
        : op == "Less_Then"                      ? WantDefinition::Compare::LessThan
                                                 : WantDefinition::Compare::None;
    d.deprecated = truth(get("deprecated"));
    d.check = trim(get("checkTree"));
    return d;
}

bool WantLibrary::parse_tree(std::string_view xml, std::vector<WantNode>& nodes, std::string& error)
{
    auto doc = parse_xml(xml, error);
    const XmlNode* tree = doc ? doc->child("tree") : nullptr;
    if (!tree) {
        if (error.empty()) error = "no tree";
        return false;
    }
    const auto p = properties(tree->child("cGZPropertySetString"));
    const auto id = p.find("id");
    const uint32_t tree_id = id == p.end() ? 0 : static_cast<uint32_t>(number(id->second));
    const XmlNode* root = tree->child("wantNode");
    if (!root) {
        error = "a tree without a root";
        return false;
    }
    read_node(*root, tree_id, -1, nodes);
    return true;
}

bool WantLibrary::parse_tuning(std::string_view xml, std::string& error)
{
    auto doc = parse_xml(xml, error);
    const XmlNode* sim = doc ? find_element(*doc, "wantSimulator") : nullptr;
    if (!sim) {
        if (error.empty()) error = "no wantSimulator";
        return false;
    }
    if (const XmlNode* levels = sim->child("levels")) {
        for (const auto& age : levels->children) {
            if (age->name != "age") continue;
            const uint32_t bit = list_bit("age", age->attr("name"));
            if (!bit) continue;
            // Listed best first: perfect .. rock bottom.
            constexpr std::string_view kNames[] = {
                "rock bottom", "severe failure", "neutral", "bronze", "silver", "gold", "perfect"};
            std::array<int, 7> out{};
            for (const auto& t : age->children) {
                for (size_t i = 0; i < std::size(kNames); ++i) {
                    if (t->attr("name") == kNames[i]) out[i] = static_cast<int>(number(t->attr("score")));
                }
            }
            m_levels[bit] = out;
        }
    }
    if (const XmlNode* cats = sim->child("categories")) {
        for (const auto& c : cats->children) {
            if (c->name != "category") continue;
            WantCategory w;
            w.id = static_cast<uint32_t>(number(c->attr("id")));
            w.name = std::string(c->attr("name"));
            w.primary_icon = static_cast<uint32_t>(number(c->attr("primaryIcon")));
            w.secondary_icon = static_cast<uint32_t>(number(c->attr("secondaryIcon")));
            m_categories.push_back(std::move(w));
        }
    }
    if (const XmlNode* skills = sim->child("skills")) {
        for (const auto& c : skills->children) {
            if (c->name == "skill") m_skills[static_cast<int>(number(c->attr("id")))] = std::string(c->attr("name"));
        }
    }
    if (const XmlNode* careers = sim->child("careers")) {
        for (const auto& c : careers->children) {
            if (c->name == "career") m_careers[static_cast<uint32_t>(number(c->attr("id")))] = std::string(c->attr("name"));
        }
    }
    return true;
}

bool WantLibrary::load(const ResourceIndex& resources, std::string& error)
{
    size_t failed = 0;
    for (const ResourceKey& key : resources.keys_of_type(kWantType)) {
        std::string e;
        auto data = resources.read(key, e);
        auto d = data ? parse_definition(std::string_view(reinterpret_cast<const char*>(data->data()), data->size()), e) : std::nullopt;
        if (d) m_definitions[d->guid] = std::move(*d);
        else ++failed;
    }
    for (const ResourceKey& key : resources.keys_of_type(kWantTreeType)) {
        std::string e;
        auto data = resources.read(key, e);
        if (!data || !parse_tree(std::string_view(reinterpret_cast<const char*>(data->data()), data->size()), m_nodes, e)) ++failed;
    }
    {
        std::string e;
        if (auto data = resources.read(kTuning, e)) parse_tuning(std::string_view(reinterpret_cast<const char*>(data->data()), data->size()), e);
        else log::warn("Wants: the tuning wasn't found ({})", e);
    }
    if (m_definitions.empty() || m_nodes.empty()) {
        error = "the game's wants weren't found (TSData/Res/Wants)";
        return false;
    }
    index();
    log::info("Wants: {} wants and fears, {} tree nodes, {} catalog categories ({} unreadable)", m_definitions.size(),
        m_nodes.size(), m_categories.size(), failed);
    return true;
}

void WantLibrary::index()
{
    m_by_want.clear();
    for (size_t i = 0; i < m_nodes.size(); ++i) m_by_want[m_nodes[i].want].push_back(static_cast<int>(i));
}

const WantDefinition* WantLibrary::find(uint32_t guid) const
{
    auto it = m_definitions.find(guid);
    return it == m_definitions.end() ? nullptr : &it->second;
}

const std::vector<int>& WantLibrary::nodes_of(uint32_t want) const
{
    static const std::vector<int> kNone;
    if (m_by_want.empty() && !m_nodes.empty()) const_cast<WantLibrary*>(this)->index();
    auto it = m_by_want.find(want);
    return it == m_by_want.end() ? kNone : it->second;
}

const WantCategory* WantLibrary::category(uint32_t id) const
{
    for (const auto& c : m_categories) {
        if (c.id == id) return &c;
    }
    return nullptr;
}

std::array<int, 7> WantLibrary::levels(uint32_t age) const
{
    if (auto it = m_levels.find(age); it != m_levels.end()) return it->second;
    // The adults' tuning, should the file be missing.
    return {0, 600, 1200, 2400, 4800, 7800, 12000};
}

int WantLibrary::points(const WantNode& node, uint32_t integer) const
{
    if (node.score_override) return *node.score_override;
    const WantDefinition* d = find(node.want);
    if (!d) return 0;
    if (d->score != 0) return d->score;
    if (d->has_number && d->multiplier > 1) return static_cast<int>(integer) * d->multiplier;
    return 0;
}

bool WantText::load(const ResourceIndex& resources, std::string& error)
{
    // The text package's lists sit in the local group, which other packages
    // use too, so they're read from the package itself.
    for (const auto& pkg : resources.packages()) {
        const auto& path = pkg->path();
        std::string file = path.filename().string(), dir = path.parent_path().filename().string();
        std::transform(file.begin(), file.end(), file.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        std::transform(dir.begin(), dir.end(), dir.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (file != "wants.package" || dir != "text") continue;
        for (const DbpfEntry& e : pkg->entries()) {
            if (e.key.type != type_ids::TextList) continue;
            std::string err;
            auto data = pkg->read(e, err);
            auto table = data ? StringTable::parse(*data, err) : std::nullopt;
            if (table) m_tables[e.key.instance] = std::move(*table);
        }
    }
    if (m_tables.empty()) {
        error = "the wants' text (TSData/Res/Text/Wants.package) wasn't found";
        return false;
    }
    return true;
}

std::string WantText::get(uint32_t table, size_t index, uint8_t language) const
{
    auto it = m_tables.find(table);
    if (it == m_tables.end()) return {};
    return it->second.get(index, language).value_or("");
}

std::vector<uint32_t> want_categories(std::string_view names, uint16_t build_type, uint16_t build_subsort)
{
    std::string n;
    for (char c : names) {
        if (std::isalnum(static_cast<unsigned char>(c))) n += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        else n += ' ';
    }
    auto has = [&](std::string_view w) { return n.find(w) != std::string::npos; };
    std::vector<uint32_t> out;
    auto add = [&](uint32_t id) { out.push_back(id); };
    // Garden: trees, shrubs and flowers, by their Build mode sub-category.
    if (build_type == 4) {
        if (build_subsort & 0x01) add(10050);
        if (build_subsort & 0x02) add(10051);
        if (build_subsort & 0x04) add(10052);
        return out;
    }
    const bool hot_tub = has("hottub") || has("spa");
    const bool coffee_table = has("coffeetable") || has("tablecoffee");
    const bool changing = has("changingtable") || has("changetable");
    if (has("chairdining") || has("diningchair")) add(10000);
    if (has("highchair")) add(10001);
    if (has("chairliving") || has("livingchair") || has("armchair") || has("chairarm")) add(10002);
    if (has("recliner")) add(10003);
    if (has("lounge")) add(10004);
    if (has("sofa") || has("loveseat") || has("couch")) add(10005);
    if (has("bedsingle") || has("singlebed")) add(10006);
    if (has("beddouble") || has("doublebed")) add(10007);
    if (has("crib")) add(10008);
    if (has("counter") || has("island")) add(10009);
    if (has("table") && !changing && !has("bar") && !coffee_table) add(10010);
    if (has("desk")) add(10011);
    if (changing) add(10012);
    if ((has("bar") && !has("barbell")) || has("minibar")) add(10013);
    if (has("plant") || has("planter")) add(10014);
    if (has("sculpture") || has("statue")) add(10015);
    if (has("painting") || has("picture") || has("poster")) add(10016);
    if (has("mirror")) add(10017);
    if (has("curtain") || has("drape")) add(10018);
    if (has("toilet")) add(10019);
    if (!hot_tub && (has("shower") || has("tub"))) add(10020);
    if (has("sink")) add(10021);
    if (hot_tub) add(10022);
    if (has("stove") || has("oven") || has("range")) add(10023);
    if (has("grill") || has("bbq") || has("barbecue")) add(10024);
    if (has("fridge") || has("refrigerator")) add(10025);
    if (has("coffee") && !coffee_table && !has("espresso")) add(10026);
    if (has("toaster")) add(10027);
    if (has("foodprocessor") || has("processor")) add(10028);
    if (has("microwave")) add(10029);
    if (has("espresso")) add(10030);
    if (has("compactor") || has("trash")) add(10031);
    if (has("dishwasher")) add(10032);
    if (has("pinball") || has("arcade") || has("videogame") || has("console")) add(10033);
    if (has("tv") || has("television")) add(10034);
    if (has("computer")) add(10035);
    if (has("stereo")) add(10036);
    if (has("phone")) add(10037);
    if (has("burglar")) add(10038);
    if (has("smoke") || has("firealarm")) add(10039);
    if (has("alarmclock") || has("clockalarm")) add(10040);
    if (has("easel")) add(10041);
    if (has("piano")) add(10042);
    if (has("bookcase") || has("bookshelf")) add(10043);
    if (has("chess") || has("foosball") || has("game") || has("pinball")) add(10044);
    if (has("telescope")) add(10045);
    if (has("workout") || has("exercise") || has("weight")) add(10046);
    if (has("dresser") || has("armoire") || has("wardrobe")) add(10047);
    if (has("toy") || has("dollhouse") || has("xylophone") || has("blocks")) add(10048);
    if (has("fireplace")) add(10049);
    return out;
}

// ---------------------------------------------------------------------------

bool SimWants::fits(const WantDefinition& want, const WantProfile& who, const WantProfile::Known& other)
{
    auto has = [](std::string_view text, std::string_view part) {
        return std::search(text.begin(), text.end(), part.begin(), part.end(), [](char a, char b) {
            return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
        }) != text.end();
    };
    const std::string_view name = want.name, check = want.check;
    const bool family = other.family != 0 && other.family != 9; // (a spouse is family, but not for this)
    const bool grown = (who.age & (want_age::Teen | want_age::Adult | want_age::Elder)) != 0;
    const bool other_grown = !other.age || (other.age & (want_age::Teen | want_age::Adult | want_age::Elder)) != 0;
    const bool like_ages = !other.age || ((who.age == want_age::Teen) == (other.age == want_age::Teen));
    // Meeting someone: only Sims it doesn't know yet; everything else is about Sims it knows.
    const bool meet = want.guid == 0x0d9acdbc || has(check, "Meet Someone");
    if (meet != !other.met) return false;
    // Romance: teens with teens, adults and elders with each other, never family.
    const bool romantic = want.folder == "Social_Romantic" || has(check, "Romance Capable") || has(check, "Kiss") ||
        has(check, "Flirt") || has(check, "Fall in Love") || has(check, "Engagement") || has(check, "Get Married") ||
        has(check, "Eligible for Marriage") || has(check, "Go Steady") || has(check, "Get Joined") || has(check, "Lover") ||
        has(check, "Have Child") || has(name, "WooHoo") || has(name, "Marry") || has(name, "Engaged") || has(name, "Married");
    const bool about_family = has(name, "Family") || has(name, "relative") || has(check, "Family");
    if (romantic && !about_family) {
        if (family || !grown || !other_grown || !like_ages) return false;
    }
    // Wants about one's family: only with family.
    if (about_family && want.subject == WantDefinition::Subject::Sim && !has(name, "Family Death") && other.family == 0) return false;
    // Nothing to want if it's so already.
    if (has(check, "Be Best Friends") && (other.flags & 0x20)) return false;
    if (has(check, "Be Friends") && (other.flags & 0x10)) return false;
    if (has(check, "Fall in Love") && (other.flags & 0x2)) return false;
    // Ages the check asks for, where the other Sim's age is known.
    if (other.age) {
        if (has(check, "Like Ages") && other.age != who.age) return false;
        if (has(check, "Other Sim Baby") && other.age != want_age::Baby) return false;
        if (has(check, "Other Sim >= Child") || has(check, "Other Sim &gt;= Child")) {
            if (other.age & (want_age::Baby | want_age::Toddler)) return false;
        }
        if (want.subject == WantDefinition::Subject::Sim && has(check, "At Least Teen") && !other_grown) return false;
    }
    return true;
}

float SimWants::advertised(const WantNode& node, const WantProfile& who, std::optional<int> relationship)
{
    float got = 0, total = 0;
    // Each ad: how well the Sim matches it (0..1), and whether it's required.
    auto take = [&](const WantAd& ad, float match) {
        if (ad.required && match <= 0) return false;
        got += static_cast<float>(ad.weight) * match;
        total += static_cast<float>(ad.weight);
        return true;
    };
    if (!take(node.age, (node.age.mask & who.age) ? 1.0f : 0.0f)) return 0;
    if (!take(node.aspiration, (node.aspiration.mask & who.aspiration) ? 1.0f : 0.0f)) return 0;
    // Personality: how far the Sim leans to the poles advertised to.
    {
        float best = 0;
        const std::pair<uint32_t, float> poles[] = {{want_trait::Nice, who.traits[0]}, {want_trait::Mean, 10 - who.traits[0]},
            {want_trait::Active, who.traits[1]}, {want_trait::Lazy, 10 - who.traits[1]}, {want_trait::Playful, who.traits[2]},
            {want_trait::Serious, 10 - who.traits[2]}, {want_trait::Outgoing, who.traits[3]}, {want_trait::Shy, 10 - who.traits[3]},
            {want_trait::Neat, who.traits[4]}, {want_trait::Sloppy, 10 - who.traits[4]}};
        for (const auto& [bit, points] : poles) {
            // Leaning past the middle counts; a Sim at 10 matches fully.
            if (node.personality.mask & bit) best = std::max(best, std::clamp((points - 5.0f) / 5.0f, 0.0f, 1.0f));
        }
        if (!take(node.personality, best)) return 0;
    }
    auto in = [](const WantAd& ad, float v) { return v >= static_cast<float>(ad.min) && v <= static_cast<float>(ad.max) ? 1.0f : 0.0f; };
    if (!take(node.aspiration_score, in(node.aspiration_score, who.aspiration_score))) return 0;
    // The relationship is with the Sim the want is about; without one it's
    // only a matter of the ad.
    if (!take(node.relationship, relationship ? in(node.relationship, static_cast<float>(*relationship)) : 0.0f)) return 0;
    if (!take(node.mood, in(node.mood, who.mood))) return 0;
    const float fraction = total > 0 ? got / total : 1.0f;
    return static_cast<float>(node.min_score) + static_cast<float>(node.max_score - node.min_score) * fraction;
}

bool SimWants::matches(const WantLibrary& lib, const WantNode& node, const WantEvent& event) const
{
    if (node.want != event.want) return false;
    const WantDefinition* d = lib.find(node.want);
    if (!d) return true;
    // What the node is about, when it says.
    if (node.object_field) {
        switch (d->subject) {
        case WantDefinition::Subject::Category:
            if (std::find(event.categories.begin(), event.categories.end(), node.object_field) == event.categories.end()) return false;
            break;
        case WantDefinition::Subject::Guid:
        case WantDefinition::Subject::Skill:
        case WantDefinition::Subject::Career:
            if (event.object != node.object_field) return false;
            break;
        default: break;
        }
    }
    if (d->has_number && node.integer_field) {
        const int64_t have = event.number, want = static_cast<int64_t>(node.integer_field) * std::max(d->multiplier, 1);
        switch (d->compare) {
        case WantDefinition::Compare::Equals: if (have != want) return false; break;
        case WantDefinition::Compare::AtLeast: if (have < want) return false; break;
        case WantDefinition::Compare::LessThan: if (have >= want) return false; break;
        case WantDefinition::Compare::None: if (have < want) return false; break;
        }
    }
    return true;
}

void SimWants::fire(const WantLibrary& lib, const WantEvent& event, double now)
{
    const auto& nodes = lib.nodes();
    // The nodes this event happens for: roots, and nodes open now.
    std::vector<int> happened;
    for (int i : lib.nodes_of(event.want)) {
        const WantNode& n = nodes[static_cast<size_t>(i)];
        if (n.parent >= 0 && !m_open.contains(i)) continue;
        if (!matches(lib, n, event)) continue;
        happened.push_back(i);
    }
    for (int i : happened) {
        const WantNode& n = nodes[static_cast<size_t>(i)];
        uint32_t sim = event.sim;
        if (auto o = m_open.find(i); o != m_open.end() && !sim) sim = o->second.sim;
        // A visible want done once is done, unless it comes back.
        if (n.parent >= 0 && n.visible && !n.regenerate) m_open.erase(i);
        // What opens up after it.
        for (int c : n.children) {
            const WantNode& child = nodes[static_cast<size_t>(c)];
            Open o;
            o.closes = child.lifetime > 0 ? now + child.lifetime : std::numeric_limits<double>::infinity();
            o.sim = child.inherit_subject ? sim : 0;
            auto [it, fresh] = m_open.try_emplace(c, o);
            if (!fresh) {
                it->second.closes = std::max(it->second.closes, o.closes);
                if (o.sim) it->second.sim = o.sim;
            }
        }
    }
}

bool SimWants::slot_matches(const WantLibrary& lib, const Slot& slot, const WantEvent& event) const
{
    if (slot.empty() || slot.want != event.want) return false;
    const WantDefinition* d = lib.find(slot.want);
    if (slot.sim && event.sim && slot.sim != event.sim) return false;
    if (slot.sim && !event.sim && d && d->subject == WantDefinition::Subject::Sim) return false;
    if (d && slot.object) {
        switch (d->subject) {
        case WantDefinition::Subject::Category:
            if (std::find(event.categories.begin(), event.categories.end(), slot.object) == event.categories.end()) return false;
            break;
        case WantDefinition::Subject::Guid:
        case WantDefinition::Subject::Skill:
        case WantDefinition::Subject::Career:
            if (event.object != slot.object) return false;
            break;
        default: break;
        }
    }
    if (d && d->has_number && slot.number) {
        switch (d->compare) {
        case WantDefinition::Compare::Equals: return event.number == slot.number;
        case WantDefinition::Compare::LessThan: return event.number < slot.number;
        default: break;
        }
        // Money adds up towards it; other numbers must reach it.
        if (d->folder == "Money") return slot.progress + event.number >= slot.number;
        return event.number >= slot.number;
    }
    return true;
}

std::vector<SimWants::Outcome> SimWants::handle(const WantLibrary& lib, const WantProfile& who, const WantEvent& event, double now)
{
    std::vector<Outcome> out;
    if (!event.silent) {
        auto check = [&](Slot& s, bool fear, size_t index) {
            if (s.empty()) return;
            const WantDefinition* d = lib.find(s.want);
            if (slot_matches(lib, s, event)) {
                out.push_back({fear, index, s.points, s.want});
                s = Slot{};
                s.fulfilled = true;
                s.serial = ++m_serial;
            } else if (s.want == event.want && d && d->folder == "Money" && event.number > 0) {
                s.progress += event.number;
            }
        };
        for (size_t i = 0; i < wants.size(); ++i) check(wants[i], false, i);
        for (size_t i = 0; i < fears.size(); ++i) check(fears[i], true, i);
    }
    fire(lib, event, now);
    // Points move the meter (the panel shows the rest).
    for (const Outcome& o : out) meter = std::clamp(meter + o.points, 0.0, static_cast<double>(lib.levels(who.age)[6]));
    if (!out.empty()) {
        // The game sometimes turns over a slot beside one that came true.
        std::uniform_real_distribution<float> u(0, 1);
        for (const Outcome& o : out) {
            std::span<Slot> row = o.fear ? std::span<Slot>(fears) : std::span<Slot>(wants);
            for (int d : {-1, 1}) {
                const int j = static_cast<int>(o.slot) + d;
                if (j < 0 || j >= static_cast<int>(row.size())) continue;
                Slot& s = row[static_cast<size_t>(j)];
                if (!s.empty() && !s.locked && u(m_rng) < 0.25f) {
                    s = Slot{};
                    s.serial = ++m_serial;
                }
            }
        }
        refresh(lib, who, now);
    }
    return out;
}

bool SimWants::shown(uint32_t want, uint32_t, uint32_t) const
{
    // The panel shows a want once, whoever or whatever it's about.
    for (const Slot& s : wants) {
        if (!s.empty() && s.want == want) return true;
    }
    for (const Slot& s : fears) {
        if (!s.empty() && s.want == want) return true;
    }
    return false;
}

namespace {

// One of the Sims a want could be about, those who mean more to the Sim more
// often: its friends rather than people it has only met, and for romance the
// one it loves or has a crush on.
size_t closest_first(const std::vector<const WantProfile::Known*>& sims, const WantDefinition& want, std::mt19937& rng)
{
    constexpr float kPerPoint = 1 / 10.0f, kInLove = 4;
    constexpr uint32_t kCrush = 0x1, kLove = 0x2, kEngaged = 0x4, kMarried = 0x8;
    const bool romantic = want.folder == "Social_Romantic" || want.folder == "Marriage";
    std::vector<float> weights;
    for (const WantProfile::Known* k : sims) {
        float w = 1 + static_cast<float>(std::abs(k->relationship)) * kPerPoint;
        if (romantic && (k->flags & (kCrush | kLove | kEngaged | kMarried))) w *= kInLove;
        weights.push_back(w);
    }
    return std::discrete_distribution<size_t>(weights.begin(), weights.end())(rng);
}

} // namespace

bool SimWants::allowed(const WantDefinition& want, const WantProfile& who, uint32_t sim)
{
    if (!who.check || want.check.empty()) return true;
    if (want.subject != WantDefinition::Subject::Sim && want.subject != WantDefinition::Subject::None) return true;
    return who.check(want, sim).value_or(true);
}

void SimWants::fill(const WantLibrary& lib, const WantProfile& who, Slot& slot, bool fear, double now)
{
    const bool came_true = slot.fulfilled; // the want it replaces came true (the panel flashes)
    struct Choice {
        int node;
        uint32_t sim;
        uint32_t object;
        float weight;
        std::vector<const WantProfile::Known*> others; // the Sims it could be about instead
    };
    std::vector<Choice> choices;
    const auto& nodes = lib.nodes();
    for (const auto& [i, open] : m_open) {
        const WantNode& n = nodes[static_cast<size_t>(i)];
        if (!n.visible || open.closes <= now) continue;
        const WantDefinition* d = lib.find(n.want);
        if (!d || d->deprecated) continue;
        const int points = lib.points(n, n.integer_field);
        if ((points < 0) != fear) continue;
        // Whom it's about: the Sim it inherited, else one the Sim knows whose
        // relationship suits the node.
        uint32_t sim = 0;
        std::optional<int> relationship;
        std::vector<const WantProfile::Known*> others;
        if (d->subject == WantDefinition::Subject::Sim) {
            sim = open.sim;
            if (sim) {
                bool fine = true;
                for (const auto& k : who.known) {
                    if (k.sim != sim) continue;
                    relationship = k.relationship;
                    fine = fits(*d, who, k);
                }
                if (!fine) continue;
            } else {
                std::vector<const WantProfile::Known*> fit;
                for (const auto& k : who.known) {
                    if (!fits(*d, who, k)) continue;
                    if (n.relationship.weight == 0 && !n.relationship.required) fit.push_back(&k);
                    else if (k.relationship >= n.relationship.min && k.relationship <= n.relationship.max) fit.push_back(&k);
                }
                if (fit.empty()) continue;
                const WantProfile::Known* k = fit[closest_first(fit, *d, m_rng)];
                sim = k->sim;
                relationship = k->relationship;
                others = fit;
            }
        }
        // What it's about otherwise: the node's own, else one picked.
        uint32_t object = n.object_field;
        if (!object && d->subject == WantDefinition::Subject::Category && !lib.categories().empty()) {
            object = lib.categories()[std::uniform_int_distribution<size_t>(0, lib.categories().size() - 1)(m_rng)].id;
        }
        if (!object && d->subject == WantDefinition::Subject::Skill && !lib.skills().empty()) {
            // A skill the Sim hasn't maxed.
            std::vector<int> open_skills;
            for (const auto& [k, name] : lib.skills()) {
                auto it = who.skills.find(k);
                if (it == who.skills.end() || it->second < 10) open_skills.push_back(k);
            }
            if (open_skills.empty()) continue;
            object = static_cast<uint32_t>(open_skills[std::uniform_int_distribution<size_t>(0, open_skills.size() - 1)(m_rng)]);
        }
        if (!object && d->subject == WantDefinition::Subject::Career && !lib.careers().empty()) {
            auto c = lib.careers().begin();
            std::advance(c, std::uniform_int_distribution<size_t>(0, lib.careers().size() - 1)(m_rng));
            object = c->first;
        }
        if (shown(n.want, object, sim)) continue;
        const float score = advertised(n, who, relationship);
        if (score <= 0) continue;
        choices.push_back({i, sim, object, score * score, std::move(others)});
    }
    if (choices.empty()) return;
    // Keep the pick independent of the map's order.
    std::sort(choices.begin(), choices.end(), [](const Choice& a, const Choice& b) { return a.node < b.node; });
    // The best advertised most often; one the game's check turns down makes
    // way for the same about another Sim, else for another want. (Checked
    // only once picked: there are hundreds open and scripts take time.)
    const Choice* pick = nullptr;
    while (!pick) {
        float total = 0;
        for (const Choice& c : choices) total += c.weight;
        if (total <= 0) return;
        float r = std::uniform_real_distribution<float>(0, total)(m_rng);
        Choice* drawn = nullptr;
        for (Choice& c : choices) {
            if (c.weight <= 0) continue;
            drawn = &c;
            if (r < c.weight) break;
            r -= c.weight;
        }
        const WantNode& n = nodes[static_cast<size_t>(drawn->node)];
        const WantDefinition& d = *lib.find(n.want);
        if (allowed(d, who, drawn->sim)) {
            pick = drawn;
            break;
        }
        std::erase_if(drawn->others, [&](const WantProfile::Known* k) { return k->sim == drawn->sim; });
        drawn->sim = 0;
        drawn->weight = 0;
        while (!drawn->others.empty() && !drawn->sim) {
            const size_t k = closest_first(drawn->others, d, m_rng);
            const uint32_t sim = drawn->others[k]->sim;
            const float score = advertised(n, who, drawn->others[k]->relationship);
            drawn->others.erase(drawn->others.begin() + static_cast<std::ptrdiff_t>(k));
            if (score <= 0) continue;
            drawn->sim = sim;
            drawn->weight = score * score;
        }
    }
    const WantNode& n = nodes[static_cast<size_t>(pick->node)];
    const WantDefinition* d = lib.find(n.want);
    Slot s;
    s.node = pick->node;
    s.want = n.want;
    s.sim = pick->sim;
    s.object = pick->object;
    s.number = static_cast<int32_t>(n.integer_field) * (d && d->has_number ? std::max(d->multiplier, 1) : 1);
    // "Earn $5000" and the like carry their amount in the name.
    if (d && d->folder == "Money" && !s.number) {
        std::string digits;
        for (char c : d->name) {
            if (std::isdigit(static_cast<unsigned char>(c))) digits += c;
        }
        if (!digits.empty()) s.number = static_cast<int32_t>(number(digits));
    }
    s.points = lib.points(n, n.integer_field);
    if (s.points == 0) s.points = fear ? -100 : 100;
    s.expires = m_open[pick->node].closes;
    s.serial = ++m_serial;
    s.fulfilled = came_true;
    slot = s;
}

void SimWants::refresh(const WantLibrary& lib, const WantProfile& who, double now)
{
    for (auto it = m_open.begin(); it != m_open.end();) {
        if (it->second.closes <= now) it = m_open.erase(it);
        else ++it;
    }
    auto pass = [&](auto& row, bool fear) {
        for (Slot& s : row) {
            if (!s.empty() && !s.locked && s.expires <= now) {
                s = Slot{};
                s.serial = ++m_serial;
            }
            if (s.empty()) fill(lib, who, s, fear, now);
        }
    };
    pass(wants, false);
    pass(fears, true);
}

void SimWants::reroll(const WantLibrary& lib, const WantProfile& who, double now, float chance)
{
    std::uniform_real_distribution<float> u(0, 1);
    auto pass = [&](auto& row) {
        for (Slot& s : row) {
            if (s.locked || (chance < 1 && u(m_rng) >= chance)) continue;
            s = Slot{};
            s.serial = ++m_serial;
        }
    };
    pass(wants);
    pass(fears);
    refresh(lib, who, now);
}

void SimWants::begin(const WantLibrary& lib, const WantProfile& who, const History& h, double now)
{
    auto fire_silent = [&](uint32_t want, uint32_t sim = 0, int32_t number = 0) {
        WantEvent e;
        e.want = want;
        e.sim = sim;
        e.number = number;
        e.silent = true;
        fire(lib, e, now);
    };
    // Its life so far, in order.
    fire_silent(want_ids::NeverSatisfied);
    fire_silent(want_ids::IsBorn);
    const std::pair<uint32_t, uint32_t> stages[] = {{want_age::Toddler, want_ids::BecomeToddler},
        {want_age::Child, want_ids::BecomeChild}, {want_age::Teen, want_ids::BecomeTeen}, {want_age::Adult, want_ids::BecomeAdult},
        {want_age::Elder, want_ids::BecomeElder}};
    for (const auto& [age, want] : stages) {
        if (who.age >= age) fire_silent(want);
    }
    // How it stands, as the game's Create a Sim sets it.
    if (h.married) fire_silent(want_ids::Marry);
    else {
        fire_silent(want_ids::CasSingle);
        fire_silent(want_ids::NeverMarried);
    }
    if (!h.has_children) {
        fire_silent(want_ids::CasChildless);
        fire_silent(want_ids::NeverHadChildren);
    }
    if (h.only_child) fire_silent(want_ids::CasOnlyChild);
    fire_silent(want_ids::CasBorn);
    for (const auto& [child, age] : h.children) {
        fire_silent(want_ids::HaveChild, child);
        const uint32_t cas = age == want_age::Toddler ? want_ids::CasSimIsToddler
            : age == want_age::Child                  ? want_ids::CasSimIsChild
            : age == want_age::Teen                   ? want_ids::CasSimIsTeen
            : age == want_age::Adult                  ? want_ids::CasSimIsAdult
            : age == want_age::Elder                  ? want_ids::CasSimIsElder
                                                      : 0;
        if (cas) fire_silent(cas, child);
    }
    if (!h.had_job) fire_silent(want_ids::NeverHadJob);
    if (!h.maxed_skill) fire_silent(want_ids::NeverMaxedSkill);
    if (!h.best_friend) fire_silent(want_ids::NeverBestFriend);
    if (!h.friend_) fire_silent(want_ids::NeverFriend);
    fire_silent(want_ids::NeverParty);
    // The triggers that are true now.
    fire_silent(want_ids::FundsAtLeast, 0, static_cast<int32_t>(std::min<int64_t>(h.funds, INT32_MAX)));
    fire_silent(want_ids::FundsLessThan, 0, static_cast<int32_t>(std::min<int64_t>(h.funds, INT32_MAX)));
    fire_silent(want_ids::SleepMinAmount);
    fire_silent(want_ids::SixHours);
    reroll(lib, who, now);
}

bool SimWants::toggle_lock(bool fear, size_t slot)
{
    Slot* s = fear ? (slot < fears.size() ? &fears[slot] : nullptr) : (slot < wants.size() ? &wants[slot] : nullptr);
    if (!s || s->empty()) return false;
    if (s->locked) {
        s->locked = false;
        return true;
    }
    if (locks_used() >= kLocks) return false;
    s->locked = true;
    return true;
}

size_t SimWants::locks_used() const
{
    size_t n = 0;
    for (const Slot& s : wants) n += s.locked ? 1 : 0;
    for (const Slot& s : fears) n += s.locked ? 1 : 0;
    return n;
}

int SimWants::to_person_data(const std::array<int, 7>& levels, double meter)
{
    // Six equal steps of the person data's -1000..1000, one per level band.
    for (size_t i = 0; i + 1 < levels.size(); ++i) {
        const double lo = levels[i], hi = levels[i + 1];
        if (meter <= hi || i + 2 == levels.size()) {
            const double t = hi > lo ? std::clamp((meter - lo) / (hi - lo), 0.0, 1.0) : 0.0;
            return static_cast<int>(std::lround(-1000.0 + (static_cast<double>(i) + t) * 2000.0 / 6.0));
        }
    }
    return 0;
}

double SimWants::from_person_data(const std::array<int, 7>& levels, int value)
{
    const double steps = (std::clamp(value, -1000, 1000) + 1000) * 6.0 / 2000.0;
    const size_t i = std::min<size_t>(static_cast<size_t>(steps), 5);
    const double t = steps - static_cast<double>(i);
    return levels[i] + (levels[i + 1] - levels[i]) * t;
}

} // namespace genie

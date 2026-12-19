#include "content/cas_catalog.h"

#include "content/property_set.h"

#include <algorithm>
#include <cstdlib>
#include <map>
#include <set>
#include <tuple>

namespace genie {
namespace {

uint32_t number(const PropertySet& p, std::string_view key)
{
    return p.get_u32(key).value_or(0);
}

// "00000002-0000-0000-0000-000000000000" -> 2: tones are stored as GUIDs
// whose first word is the tone. Anything else (an alien or custom tone) is -1.
int tone_of(const std::string* guid)
{
    if (!guid || guid->size() < 8) return 0;
    const std::string_view rest = std::string_view(*guid).substr(8);
    if (rest.find_first_not_of("-0") != std::string_view::npos) return -1;
    return static_cast<int>(std::strtoul(guid->substr(0, 8).c_str(), nullptr, 16));
}

std::string lower(std::string s)
{
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// A part's name without its color: "afhairlong_brown" -> "afhairlong".
std::string style_of(const CasPart& p)
{
    const size_t u = p.name.rfind('_');
    return lower(u == std::string::npos ? p.name : p.name.substr(0, u));
}

} // namespace

bool CasPart::fits(char age_letter, char gender_letter) const
{
    if ((age & age_flag(age_letter)) == 0) return false;
    return (gender & (gender_letter == 'm' ? cas::kMale : cas::kFemale)) != 0;
}

void CasCatalog::load(const ResourceIndex& resources)
{
    m_parts.clear();
    for (const ResourceKey& key : resources.keys_of_type(type_ids::SkinEntry)) {
        std::string error;
        auto data = resources.read(key, error);
        auto props = data ? PropertySet::parse(*data, error) : std::nullopt;
        if (!props) continue;
        if (const std::string* type = props->get("type"); type && *type != "skin") continue;
        CasPart p;
        p.key = key;
        if (const std::string* n = props->get("name")) p.name = *n;
        if (const std::string* f = props->get("family")) p.family = *f;
        p.age = number(*props, "age");
        p.gender = number(*props, "gender");
        p.category = number(*props, "category");
        p.outfit = number(*props, "outfit");
        p.flags = number(*props, "flags");
        p.skin_tone = tone_of(props->get("skintone"));
        p.hair_tone = tone_of(props->get("hairtone"));
        m_parts.push_back(std::move(p));
    }
    std::sort(m_parts.begin(), m_parts.end(), [](const CasPart& a, const CasPart& b) {
        if (a.name != b.name) return lower(a.name) < lower(b.name);
        return std::tie(a.key.group, a.key.instance_high, a.key.instance) < std::tie(b.key.group, b.key.instance_high, b.key.instance);
    });
}

std::vector<const CasPart*> CasCatalog::parts(uint32_t outfit, char age, char gender, uint32_t category) const
{
    std::vector<const CasPart*> out;
    std::set<std::string> seen;
    for (const CasPart& p : m_parts) {
        if (p.outfit != outfit || !p.in_cas() || !p.fits(age, gender) || p.name.empty()) continue;
        if (category && (p.category & category) == 0) continue;
        // Create a Sim's own preview copies ("CASIE_") stand in for parts it
        // lists under their own names.
        if (p.name.starts_with("CASIE_")) continue;
        // The same part is often listed by several packages.
        if (!seen.insert(lower(p.name)).second) continue;
        out.push_back(&p);
    }
    return out;
}

std::vector<const CasPart*> CasCatalog::hair_styles(char age, char gender, int hair_tone) const
{
    std::map<std::string, const CasPart*> styles;
    for (const CasPart* p : parts(cas::kHair, age, gender)) {
        auto [it, added] = styles.emplace(style_of(*p), p);
        if (!added && it->second->hair_tone != hair_tone && p->hair_tone == hair_tone) it->second = p;
    }
    std::vector<const CasPart*> out;
    for (const auto& [style, p] : styles) out.push_back(p);
    return out;
}

const CasPart* CasCatalog::recolor(const CasPart& part, int hair_tone) const
{
    if (part.hair_tone == hair_tone) return &part;
    const std::string style = style_of(part);
    for (const CasPart& p : m_parts) {
        if (p.outfit == part.outfit && p.hair_tone == hair_tone && p.age == part.age && p.gender == part.gender && p.in_cas() &&
            !p.name.starts_with("CASIE_") && style_of(p) == style) {
            return &p;
        }
    }
    return &part;
}

const CasPart* CasCatalog::default_face(char age, char gender, int skin_tone) const
{
    const CasPart* fallback = nullptr;
    for (const CasPart& p : m_parts) {
        if (p.outfit != cas::kFace || (p.category & cas::kSkin) == 0 || !p.in_cas() || !p.fits(age, gender)) continue;
        if (p.skin_tone == skin_tone) return &p;
        if (!fallback && p.skin_tone > 0) fallback = &p;
    }
    return fallback;
}

const CasPart* CasCatalog::find(const ResourceKey& key) const
{
    for (const CasPart& p : m_parts) {
        if (p.key == key) return &p;
    }
    return nullptr;
}

SimLook CasCatalog::default_look(char age, char gender, int skin_tone, int hair_tone, uint32_t seed) const
{
    SimLook look;
    look.age = age;
    look.gender = gender;
    look.skin_tone = skin_tone;
    if (const CasPart* face = default_face(age, gender, skin_tone)) look.parts.push_back({"face", face->key});
    // Babies are bald; everyone else gets a hair style without a hat.
    if (age != 'b') {
        std::vector<const CasPart*> hair = hair_styles(age, gender, hair_tone);
        std::erase_if(hair, [](const CasPart* p) { return (p->flags & cas::kHat) != 0 || p->name.find("bald") != std::string::npos; });
        if (!hair.empty()) look.parts.push_back({"hair", recolor(*hair[seed % hair.size()], hair_tone)->key});
    }
    std::vector<const CasPart*> bodies = parts(cas::kBody, age, gender, cas::kEveryday);
    if (!bodies.empty()) look.parts.push_back({"body", bodies[(seed / 7) % bodies.size()]->key});
    return look;
}

} // namespace genie

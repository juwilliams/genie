#include "content/game_install.h"

#include <algorithm>
#include <cctype>
#include <format>

namespace genie {
namespace {

// Lower-case letters and digits only: "The Sims 2 H&M Fashion Stuff" -> "thesims2hmfashionstuff".
std::string normalize(std::string_view s)
{
    std::string out;
    for (const unsigned char c : s) {
        if (std::isalnum(c)) out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

bool strip_prefix(std::string& s, std::string_view prefix)
{
    if (!s.starts_with(prefix)) return false;
    s.erase(0, prefix.size());
    return true;
}

bool strip_suffix(std::string& s, std::string_view suffix)
{
    if (!s.ends_with(suffix)) return false;
    s.erase(s.size() - suffix.size());
    return true;
}

std::string folder_name(const std::filesystem::path& folder)
{
    auto name = folder.filename();
    if (name.empty()) name = folder.parent_path().filename(); // trailing separator
    return name.string();
}

bool same_folder(const std::filesystem::path& a, const std::filesystem::path& b)
{
    std::error_code ec;
    if (std::filesystem::equivalent(a, b, ec)) return true;
    return a.lexically_normal() == b.lexically_normal();
}

} // namespace

const std::vector<ProductInfo>& all_products()
{
    // Release order (North America). Folder names are compared after normalize(),
    // with a leading "The Sims 2" and a trailing "Stuff" or "Stuff Pack" dropped.
    static const std::vector<ProductInfo> products = {
        {Product::Base, "Base", "The Sims 2", {"", "base", "basegame"}},
        {Product::University, "EP1", "University", {"university"}},
        {Product::Nightlife, "EP2", "Nightlife", {"nightlife"}},
        {Product::OpenForBusiness, "EP3", "Open for Business", {"openforbusiness", "business"}},
        {Product::FamilyFun, "SP1", "Family Fun Stuff", {"familyfun"}},
        {Product::GlamourLife, "SP2", "Glamour Life Stuff", {"glamourlife"}},
        {Product::Pets, "EP4", "Pets", {"pets"}},
        {Product::HappyHoliday, "SP3", "Happy Holiday Stuff", {"happyholiday", "holidayparty", "holidaypartypack", "holiday"}},
        {Product::Seasons, "EP5", "Seasons", {"seasons"}},
        {Product::Celebration, "SP4", "Celebration! Stuff", {"celebration"}},
        {Product::HMFashion, "SP5", "H&M Fashion Stuff", {"hmfashion", "handmfashion"}},
        {Product::BonVoyage, "EP6", "Bon Voyage", {"bonvoyage"}},
        {Product::TeenStyle, "SP6", "Teen Style Stuff", {"teenstyle"}},
        {Product::FreeTime, "EP7", "FreeTime", {"freetime"}},
        {Product::KitchenBath, "SP7", "Kitchen & Bath Interior Design Stuff",
            {"kitchenbath", "kitchenandbath", "kitchenbathinteriordesign", "kitchenandbathinteriordesign"}},
        {Product::IkeaHome, "SP8", "IKEA Home Stuff", {"ikeahome", "ikea"}},
        {Product::ApartmentLife, "EP8", "Apartment Life", {"apartmentlife"}},
        {Product::MansionGarden, "SP9", "Mansion & Garden Stuff", {"mansiongarden", "mansionandgarden", "mansionsandgardens", "mansionsgardens"}},
    };
    return products;
}

const ProductInfo& product_info(Product p)
{
    return all_products().at(static_cast<size_t>(p));
}

std::optional<Product> identify_product_folder(const std::filesystem::path& folder)
{
    std::string n = normalize(folder_name(folder));
    if (n.empty()) return std::nullopt;

    // Collection layouts: "<Collection>\EP3", "<Collection>\SP9", "<Collection>\Base".
    // The game's own code for Mansion & Garden is EP9.
    if (n == "ep9") return Product::MansionGarden;
    for (const auto& info : all_products()) {
        if (n == normalize(info.code)) return info.product;
    }

    // Retail layouts: "The Sims 2 University", "The Sims 2 Glamour Life Stuff".
    const bool had_title = strip_prefix(n, "thesims2");
    if (!strip_suffix(n, "stuffpack")) strip_suffix(n, "stuff");
    for (const auto& info : all_products()) {
        for (const auto alias : info.folder_names) {
            if (alias.empty() && !had_title) continue; // a bare folder name says nothing
            if (n == alias) return info.product;
        }
    }
    return std::nullopt;
}

bool is_product_root(const std::filesystem::path& folder)
{
    std::error_code ec;
    return std::filesystem::is_directory(folder / "TSData" / "Res", ec);
}

bool GameInstall::add(Product p, const std::filesystem::path& root)
{
    if (has(p)) return false;
    m_mask |= product_bit(p);
    InstalledProduct ip{p, root};
    const auto at = std::upper_bound(m_products.begin(), m_products.end(), ip,
        [](const InstalledProduct& a, const InstalledProduct& b) { return a.product < b.product; });
    m_products.insert(at, std::move(ip));
    return true;
}

const InstalledProduct* GameInstall::find(Product p) const
{
    for (const auto& ip : m_products) {
        if (ip.product == p) return &ip;
    }
    return nullptr;
}

std::filesystem::path GameInstall::base_root() const
{
    if (const auto* b = find(Product::Base)) return b->root;
    return m_products.empty() ? std::filesystem::path{} : m_products.front().root;
}

std::vector<std::filesystem::path> GameInstall::resource_roots() const
{
    std::vector<std::filesystem::path> out;
    out.reserve(m_products.size());
    for (const auto& ip : m_products) out.push_back(ip.res());
    return out;
}

std::filesystem::path GameInstall::find_res_file(const std::filesystem::path& relative) const
{
    std::error_code ec;
    for (auto it = m_products.rbegin(); it != m_products.rend(); ++it) {
        const auto p = it->res() / relative;
        if (std::filesystem::is_regular_file(p, ec)) return p;
    }
    return {};
}

GameInstall GameInstall::discover(const std::filesystem::path& game_path, const Options& options,
    std::vector<std::string>& warnings)
{
    GameInstall gi;
    std::vector<std::filesystem::path> seen;
    auto already_seen = [&](const std::filesystem::path& folder) {
        return std::any_of(seen.begin(), seen.end(), [&](const auto& s) { return same_folder(s, folder); });
    };

    // A product folder. Named folders (the base game and the user's list) are
    // reported when they can't be used; folders found by scanning are skipped quietly.
    auto consider = [&](const std::filesystem::path& folder, bool named) {
        if (already_seen(folder)) return;
        if (!is_product_root(folder)) {
            if (named) warnings.push_back(std::format("{} has no TSData/Res folder", folder.string()));
            return;
        }
        auto product = identify_product_folder(folder);
        if (!product) {
            if (named) warnings.push_back(std::format("Can't tell which pack {} holds from its name; skipped", folder.string()));
            return;
        }
        seen.push_back(folder);
        if (!gi.add(*product, folder)) {
            warnings.push_back(std::format("{} found twice; using {}, skipping {}", product_info(*product).name,
                gi.find(*product)->root.string(), folder.string()));
        }
    };

    // Looks for product folders up to `depth` levels below `dir`, not descending into products.
    auto scan = [&](const std::filesystem::path& dir, int depth, auto& self) -> void {
        std::error_code ec;
        std::vector<std::filesystem::path> subdirs;
        for (std::filesystem::directory_iterator it(dir, std::filesystem::directory_options::skip_permission_denied, ec), end;
             !ec && it != end; it.increment(ec)) {
            std::error_code dec;
            if (it->is_directory(dec)) subdirs.push_back(it->path());
        }
        std::sort(subdirs.begin(), subdirs.end());
        for (const auto& sub : subdirs) {
            if (is_product_root(sub)) consider(sub, false);
            else if (depth > 1) self(sub, depth - 1, self);
        }
    };

    // The configured folder is the base game unless its name says it is a pack.
    if (is_product_root(game_path)) {
        const auto product = identify_product_folder(game_path).value_or(Product::Base);
        seen.push_back(game_path);
        gi.add(product, game_path);
    }

    for (const auto& extra : options.extra_paths) consider(extra, true);

    if (options.scan) {
        // A collection folder that holds the products ("...\The Sims 2 Ultimate Collection").
        scan(game_path, 2, scan);
        if (is_product_root(game_path)) {
            // Retail discs install each pack beside the base game ("EA GAMES\The Sims 2 Nightlife").
            const auto parent = game_path.parent_path();
            if (!parent.empty() && parent != game_path) scan(parent, 1, scan);
            // Collections nest them one level deeper ("<Collection>\Base", "<Other collection>\EP4").
            const auto code = identify_product_folder(game_path);
            const std::string n = normalize(folder_name(game_path));
            const bool coded = code && (n == "base" || n.size() == 3);
            const auto grandparent = parent.parent_path();
            if (coded && !grandparent.empty() && grandparent != parent) scan(grandparent, 2, scan);
        }
    }

    if (gi.m_products.empty()) {
        warnings.push_back(std::format("No game found under {}", game_path.string()));
    } else if (!gi.has(Product::Base)) {
        warnings.push_back("The base game's folder was not found; only packs were indexed");
    }
    return gi;
}

} // namespace genie

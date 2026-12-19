#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace genie {

// The Sims 2 products: the base game, its expansion packs (EP) and stuff packs (SP).
// Each installed product is a folder with its own TSData/Res tree. The game layers
// them: the base game first, then each pack in the order it was released, with a
// later pack's copy of a resource replacing an earlier one.
enum class Product : uint8_t {
    Base,
    University,        // EP1
    Nightlife,         // EP2
    OpenForBusiness,   // EP3
    FamilyFun,         // SP1
    GlamourLife,       // SP2
    Pets,              // EP4
    HappyHoliday,      // SP3 (also the earlier Holiday Party Pack)
    Seasons,           // EP5
    Celebration,       // SP4
    HMFashion,         // SP5
    BonVoyage,         // EP6
    TeenStyle,         // SP6
    FreeTime,          // EP7
    KitchenBath,       // SP7
    IkeaHome,          // SP8
    ApartmentLife,     // EP8
    MansionGarden,     // SP9 (the game itself calls it EP9)
    Count,
};

inline constexpr size_t kProductCount = static_cast<size_t>(Product::Count);

struct ProductInfo {
    Product product;
    std::string_view code;   // "Base", "EP1".."EP8", "SP1".."SP9": the folder names the
                             // Ultimate Collection uses under each of its collection folders
    std::string_view name;   // English title
    // Retail folder names under "EA GAMES" (without "The Sims 2 "), compared with
    // case, spaces and punctuation ignored.
    std::vector<std::string_view> folder_names;
};

// The products in load order (release order). Enum value == index.
const std::vector<ProductInfo>& all_products();
const ProductInfo& product_info(Product p);

// Bit (1 << product) for every installed product, for scripts that ask which packs are present.
using ProductMask = uint32_t;
inline constexpr ProductMask product_bit(Product p) { return ProductMask{1} << static_cast<unsigned>(p); }

// Works out which product a folder holds from its name ("EP3", "SP9", "Base",
// "The Sims 2 University", "Apartment Life", ...). Empty if it can't tell.
std::optional<Product> identify_product_folder(const std::filesystem::path& folder);

// True when `folder` holds a product: it has a TSData/Res folder.
bool is_product_root(const std::filesystem::path& folder);

struct InstalledProduct {
    Product product = Product::Base;
    std::filesystem::path root; // the folder holding TSData (and TSBin)
    std::filesystem::path res() const { return root / "TSData" / "Res"; }
};

// The installed products found for a game folder, in load order.
class GameInstall {
public:
    struct Options {
        // Extra product folders named by the user (config "expansionPaths"). Each
        // must hold TSData/Res; its product is worked out from its name, and
        // folders whose name doesn't say are skipped with a warning.
        std::vector<std::filesystem::path> extra_paths;
        // Also look beside the base game for the packs, as retail discs and the
        // collections install them.
        bool scan = true;
    };

    // `game_path` is the base game folder (config "gameDataPath"), or a collection
    // folder that holds the products. Messages about folders that were skipped go
    // to `warnings`.
    static GameInstall discover(const std::filesystem::path& game_path, const Options& options,
        std::vector<std::string>& warnings);

    const std::vector<InstalledProduct>& products() const { return m_products; }
    bool has(Product p) const { return (m_mask & product_bit(p)) != 0; }
    ProductMask mask() const { return m_mask; }
    const InstalledProduct* find(Product p) const;
    // The base game's folder (or the first product found when there is no base game).
    std::filesystem::path base_root() const;

    // Every product's TSData/Res, in load order.
    std::vector<std::filesystem::path> resource_roots() const;
    // A loose file under TSData/Res (e.g. "UI/Fonts/FontStyle.ini") from the latest
    // product that has it. Empty if none does.
    std::filesystem::path find_res_file(const std::filesystem::path& relative) const;

    // Adds a product folder; one product is kept per kind (the first one added wins).
    // Returns false if that product is already present.
    bool add(Product p, const std::filesystem::path& root);

private:
    std::vector<InstalledProduct> m_products; // sorted by load order
    ProductMask m_mask = 0;
};

} // namespace genie

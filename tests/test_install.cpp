#include "test_framework.h"

#include "content/game_install.h"
#include "core/config.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace genie;

namespace {

namespace fs = std::filesystem;

// A product folder: <root>/TSData/Res.
void make_product(const fs::path& root)
{
    fs::create_directories(root / "TSData" / "Res");
}

fs::path fresh_dir(const char* name)
{
    const auto dir = fs::temp_directory_path() / name;
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

std::vector<Product> products_of(const GameInstall& gi)
{
    std::vector<Product> out;
    for (const auto& p : gi.products()) out.push_back(p.product);
    return out;
}

} // namespace

TEST_CASE("product folders are recognized by retail name and collection code")
{
    CHECK(identify_product_folder("The Sims 2") == Product::Base);
    CHECK(identify_product_folder("Base") == Product::Base);
    CHECK(identify_product_folder("The Sims 2 University") == Product::University);
    CHECK(identify_product_folder("The Sims 2 Open For Business") == Product::OpenForBusiness);
    CHECK(identify_product_folder("The Sims 2 Glamour Life Stuff") == Product::GlamourLife);
    CHECK(identify_product_folder("The Sims 2 H&M Fashion Stuff") == Product::HMFashion);
    CHECK(identify_product_folder("The Sims 2 Kitchen & Bath Interior Design Stuff") == Product::KitchenBath);
    CHECK(identify_product_folder("The Sims 2 Mansion and Garden Stuff") == Product::MansionGarden);
    CHECK(identify_product_folder("The Sims 2 FreeTime") == Product::FreeTime);
    CHECK(identify_product_folder("EP3") == Product::OpenForBusiness);
    CHECK(identify_product_folder("ep8") == Product::ApartmentLife);
    CHECK(identify_product_folder("SP9") == Product::MansionGarden);
    CHECK(identify_product_folder("EP9") == Product::MansionGarden);
    CHECK(identify_product_folder("Apartment Life") == Product::ApartmentLife);
    CHECK(!identify_product_folder("sims2"));
    CHECK(!identify_product_folder("Double Deluxe"));
    CHECK(!identify_product_folder("The Sims 3"));

    // The table is in load order and indexed by the enum.
    const auto& all = all_products();
    CHECK(all.size() == kProductCount);
    for (size_t i = 0; i < all.size(); ++i) CHECK(static_cast<size_t>(all[i].product) == i);
    CHECK(product_info(Product::Seasons).code == "EP5");
}

TEST_CASE("retail packs installed beside the base game are found in release order")
{
    const auto dir = fresh_dir("genie_install_retail");
    make_product(dir / "The Sims 2");
    make_product(dir / "The Sims 2 Seasons");
    make_product(dir / "The Sims 2 University");
    make_product(dir / "The Sims 2 Family Fun Stuff");
    make_product(dir / "The Sims 3");           // not ours: skipped quietly
    fs::create_directories(dir / "The Sims 2 Pets"); // no TSData/Res: not installed

    std::vector<std::string> warnings;
    const auto gi = GameInstall::discover(dir / "The Sims 2", {}, warnings);
    CHECK(warnings.empty());
    CHECK((products_of(gi) == std::vector<Product>{Product::Base, Product::University, Product::FamilyFun, Product::Seasons}));
    CHECK(gi.has(Product::Seasons) && !gi.has(Product::Pets));
    CHECK(gi.mask() == (product_bit(Product::Base) | product_bit(Product::University) | product_bit(Product::FamilyFun) |
                           product_bit(Product::Seasons)));
    CHECK(gi.base_root() == dir / "The Sims 2");

    // Loose files come from the latest pack that has one.
    fs::create_directories(dir / "The Sims 2" / "TSData" / "Res" / "UI");
    fs::create_directories(dir / "The Sims 2 Seasons" / "TSData" / "Res" / "UI");
    std::ofstream(dir / "The Sims 2" / "TSData" / "Res" / "UI" / "a.ini") << "base";
    std::ofstream(dir / "The Sims 2" / "TSData" / "Res" / "UI" / "b.ini") << "base";
    std::ofstream(dir / "The Sims 2 Seasons" / "TSData" / "Res" / "UI" / "a.ini") << "ep5";
    CHECK(gi.find_res_file(fs::path("UI") / "a.ini") == dir / "The Sims 2 Seasons" / "TSData" / "Res" / "UI" / "a.ini");
    CHECK(gi.find_res_file(fs::path("UI") / "b.ini") == dir / "The Sims 2" / "TSData" / "Res" / "UI" / "b.ini");
    CHECK(gi.find_res_file("missing.ini").empty());

    // Turning the scan off keeps only the base game.
    GameInstall::Options no_scan;
    no_scan.scan = false;
    CHECK(products_of(GameInstall::discover(dir / "The Sims 2", no_scan, warnings)) == std::vector<Product>{Product::Base});
    fs::remove_all(dir);
}

TEST_CASE("collection layouts are found from the base folder or the collection folder")
{
    const auto dir = fresh_dir("genie_install_collection");
    const auto uc = dir / "The Sims 2 Ultimate Collection";
    make_product(uc / "Double Deluxe" / "Base");
    make_product(uc / "Double Deluxe" / "EP2");
    make_product(uc / "Double Deluxe" / "SP4");
    make_product(uc / "Apartment Life" / "EP8");
    make_product(uc / "Fun with Pets" / "SP9");
    make_product(uc / "Fun with Pets" / "EP4");
    const std::vector<Product> expected{Product::Base, Product::Nightlife, Product::Pets, Product::Celebration,
        Product::ApartmentLife, Product::MansionGarden};

    std::vector<std::string> warnings;
    auto gi = GameInstall::discover(uc / "Double Deluxe" / "Base", {}, warnings);
    CHECK(warnings.empty());
    CHECK(products_of(gi) == expected);

    gi = GameInstall::discover(uc, {}, warnings);
    CHECK(warnings.empty());
    CHECK(products_of(gi) == expected);
    CHECK(gi.base_root() == uc / "Double Deluxe" / "Base");
    fs::remove_all(dir);
}

TEST_CASE("pack folders named in the config are added, and unusable ones reported")
{
    const auto dir = fresh_dir("genie_install_extra");
    make_product(dir / "games" / "sims2");
    make_product(dir / "elsewhere" / "The Sims 2 Bon Voyage");
    make_product(dir / "elsewhere" / "my pack");
    fs::create_directories(dir / "elsewhere" / "The Sims 2 Nightlife"); // no TSData/Res

    GameInstall::Options opts;
    opts.extra_paths = {dir / "elsewhere" / "The Sims 2 Bon Voyage", dir / "elsewhere" / "my pack",
        dir / "elsewhere" / "The Sims 2 Nightlife"};
    std::vector<std::string> warnings;
    const auto gi = GameInstall::discover(dir / "games" / "sims2", opts, warnings);
    CHECK((products_of(gi) == std::vector<Product>{Product::Base, Product::BonVoyage}));
    CHECK(warnings.size() == 2);

    // Nothing there at all.
    warnings.clear();
    CHECK(GameInstall::discover(dir / "nowhere", {}, warnings).products().empty());
    CHECK(warnings.size() == 1);
    fs::remove_all(dir);
}

TEST_CASE("config reads expansion folders")
{
    std::string error;
    auto cfg = Config::parse(R"({"gameDataPath": "C:/g", "expansionPaths": ["C:/a", "D:/b"], "scanForExpansions": false})", error);
    CHECK(cfg && cfg->expansion_paths.size() == 2 && !cfg->scan_for_expansions);
    cfg = Config::parse(R"({"gameDataPath": "C:/g"})", error);
    CHECK(cfg && cfg->expansion_paths.empty() && cfg->scan_for_expansions);
    CHECK(!Config::parse(R"({"gameDataPath": "C:/g", "expansionPaths": "C:/a"})", error));
}

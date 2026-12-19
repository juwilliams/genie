#include "test_framework.h"

#include "content/cas_catalog.h"
#include "content/sim.h"

using namespace genie;

TEST_CASE("age letters and the game's age bits convert both ways")
{
    CHECK(age_flag('p') == 1);
    CHECK(age_flag('c') == 2);
    CHECK(age_flag('t') == 4);
    CHECK(age_flag('a') == 8);
    CHECK(age_flag('e') == 16);
    CHECK(age_flag('b') == 32);
    for (char a : {'b', 'p', 'c', 't', 'a', 'e'}) CHECK(age_letter(age_flag(a)) == a);
}

TEST_CASE("a Create a Sim part fits the ages and genders its flags name")
{
    CasPart part;
    part.age = age_flag('t') | age_flag('a');
    part.gender = cas::kFemale;
    CHECK(part.fits('a', 'f'));
    CHECK(part.fits('t', 'f'));
    CHECK(!part.fits('e', 'f'));
    CHECK(!part.fits('a', 'm'));
    CHECK(part.in_cas());
    part.flags = cas::kHidden;
    CHECK(!part.in_cas());
}

TEST_CASE("an empty catalog offers no parts and no look")
{
    CasCatalog catalog;
    CHECK(catalog.size() == 0);
    CHECK(catalog.parts(cas::kHair, 'a', 'f').empty());
    CHECK(catalog.default_face('a', 'f', 2) == nullptr);
    const SimLook look = catalog.default_look('a', 'm', 3, cas::kBlack);
    CHECK(look.age == 'a');
    CHECK(look.gender == 'm');
    CHECK(look.skin_tone == 3);
    CHECK(look.parts.empty());
}

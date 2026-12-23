#include "test_framework.h"

#include "app/food_dialog.h"

using genie::FoodOrder;

TEST_CASE("Food dialog: opens with what fits and is priced by the unit")
{
    FoodOrder o = FoodOrder::opening(50, 2, 50, 200);
    CHECK(o.units == 20);
    CHECK(o.food_cost() == 40);
    CHECK(o.total_cost() == 90);
    CHECK(o.fill() == 70.0f / 200.0f);

    // Less than the first amount fits.
    CHECK(FoodOrder::opening(190, 1, 0, 200).units == 10);
}

TEST_CASE("Food dialog: the arrows stay between one step and a full fridge")
{
    FoodOrder o = FoodOrder::opening(100, 1, 0, 145);
    o.change(1);
    CHECK(o.units == 30);
    o.change(5);
    CHECK(o.units == 45); // full
    CHECK(o.fill() == 1.0f);
    o.change(-20);
    CHECK(o.units == 10);
}

TEST_CASE("Food dialog: nothing to buy into a full fridge, or none")
{
    FoodOrder full = FoodOrder::opening(200, 1, 0, 200);
    full.change(1);
    CHECK(full.units == 0);
    full.change(-1);
    CHECK(full.units == 0);
    CHECK(full.fill() == 1.0f);
    const FoodOrder none = FoodOrder::opening(0, 1, 0, 0);
    CHECK(none.units == 0);
    CHECK(none.fill() == 0.0f);
}

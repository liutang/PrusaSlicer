// Step 3 of doc/specs/mixed-color-sublayer.md: sublayer groups and component ordering, without G-code.

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include "libslic3r/Feature/FullSpectrum/MixedSubLayer.hpp"
#include "libslic3r/libslic3r.h"

#include <vector>

using namespace Slic3r::FullSpectrum;
using Catch::Approx;

namespace {

VirtualExtruder blend(unsigned int id, VirtualExtruderComponents components)
{
    VirtualExtruder ve;
    ve.id         = id;
    ve.components = std::move(components);
    return ve;
}

} // namespace

TEST_CASE("Sublayer group splits the layer by ratio, lowest extruder first", "[MixedSubLayer]")
{
    // Given out of order on purpose: the group is always ascending.
    const auto group = make_mixed_sub_layer_group(blend(9, {{3, 0.25}, {1, 0.75}}), 0.2, 8);
    REQUIRE(group.has_value());
    CHECK(group->virtual_extruder_id == 9);
    CHECK(group->components == std::vector<unsigned int>{0, 2}); // 0-based
    REQUIRE(group->sub_heights.size() == 2);
    CHECK(group->sub_heights[0] == Approx(0.15));
    CHECK(group->sub_heights[1] == Approx(0.05));
    CHECK(group->top_component() == 2);

    SECTION("flow ratio is the sublayer share of the layer") {
        CHECK(group->flow_ratio(0) == Approx(0.75));
        CHECK(group->flow_ratio(1) == Approx(0.25));
    }
    SECTION("sublayer tops stack from the layer bottom and the last ends at print_z") {
        CHECK(group->sub_layer_top_z(1.0, 0) == Approx(0.95)); // 0.8 + 0.15
        CHECK(group->sub_layer_top_z(1.0, 1) == 1.0);           // exact, no rounding
    }
    SECTION("component lookup") {
        CHECK(group->component_index(0) == 0u);
        CHECK(group->component_index(2) == 1u);
        CHECK_FALSE(group->component_index(1).has_value());
    }
}

TEST_CASE("Sublayer group normalizes and cleans the components", "[MixedSubLayer]")
{
    SECTION("ratios that do not sum to one are normalized") {
        const auto group = make_mixed_sub_layer_group(blend(9, {{1, 1.0}, {2, 1.0}, {3, 2.0}}), 0.2, 8);
        REQUIRE(group.has_value());
        CHECK(group->sub_heights[0] == Approx(0.05));
        CHECK(group->sub_heights[1] == Approx(0.05));
        CHECK(group->sub_heights[2] == Approx(0.10));
    }
    SECTION("a repeated extruder is merged") {
        const auto group = make_mixed_sub_layer_group(blend(9, {{2, 0.25}, {1, 0.5}, {2, 0.25}}), 0.2, 8);
        REQUIRE(group.has_value());
        CHECK(group->components == std::vector<unsigned int>{0, 1});
        CHECK(group->sub_heights[1] == Approx(0.1));
    }
    SECTION("zero ratios and extruders the printer does not have are dropped") {
        const auto group = make_mixed_sub_layer_group(blend(9, {{1, 0.5}, {2, 0.0}, {5, 0.5}, {3, 0.5}}), 0.2, 4);
        REQUIRE(group.has_value());
        CHECK(group->components == std::vector<unsigned int>{0, 2});
    }
    SECTION("fewer than two usable components gives no group") {
        CHECK_FALSE(make_mixed_sub_layer_group(blend(9, {{1, 1.0}}), 0.2, 8).has_value());
        CHECK_FALSE(make_mixed_sub_layer_group(blend(9, {{1, 1.0}, {9, 1.0}}), 0.2, 8).has_value());
    }
    SECTION("a gradient gives no group") {
        VirtualExtruder ve = blend(9, {});
        ve.gradient        = VirtualExtruderGradient{};
        ve.gradient->stops = {{1, 0.0}, {2, 1.0}};
        CHECK_FALSE(make_mixed_sub_layer_group(ve, 0.2, 8).has_value());
    }
    SECTION("a zero layer height gives no group") {
        CHECK_FALSE(make_mixed_sub_layer_group(blend(9, {{1, 0.5}, {2, 0.5}}), 0.0, 8).has_value());
    }
}

TEST_CASE("Sublayer groups are found by virtual id and layer height", "[MixedSubLayer]")
{
    MixedSubLayerGroups groups;
    groups.push_back(*make_mixed_sub_layer_group(blend(9, {{1, 0.5}, {2, 0.5}}), 0.2, 8));
    groups.push_back(*make_mixed_sub_layer_group(blend(9, {{1, 0.5}, {2, 0.5}}), 0.1, 8));
    REQUIRE(find_mixed_sub_layer_group(groups, 9, 0.2) == &groups[0]);
    REQUIRE(find_mixed_sub_layer_group(groups, 9, 0.1) == &groups[1]);
    CHECK(find_mixed_sub_layer_group(groups, 10, 0.2) == nullptr);
    CHECK(find_mixed_sub_layer_group(groups, 9, 0.3) == nullptr);
}

TEST_CASE("Component order inside a blend is enforced", "[MixedSubLayer]")
{
    MixedSubLayerGroups groups{*make_mixed_sub_layer_group(blend(9, {{1, 0.5}, {3, 0.5}}), 0.2, 8)};

    SECTION("an order that already fits is kept") {
        std::vector<unsigned int> extruders{1, 2, 3};
        enforce_mixed_component_order(extruders, groups);
        CHECK(extruders == std::vector<unsigned int>{1, 2, 3});
    }
    SECTION("the optimizer starting on the top component is flipped, the rest keeps its place") {
        // The layer starts with 3 (the last extruder of the previous layer), which must wait for 1.
        std::vector<unsigned int> extruders{3, 2, 1};
        enforce_mixed_component_order(extruders, groups);
        CHECK(extruders == std::vector<unsigned int>{2, 1, 3});
    }
    SECTION("no groups leaves the order alone") {
        std::vector<unsigned int> extruders{3, 2, 1};
        enforce_mixed_component_order(extruders, {});
        CHECK(extruders == std::vector<unsigned int>{3, 2, 1});
    }
    SECTION("a component missing from the layer adds no constraint") {
        std::vector<unsigned int> extruders{3, 2};
        enforce_mixed_component_order(extruders, groups);
        CHECK(extruders == std::vector<unsigned int>{3, 2});
    }
    SECTION("two blends sharing a component are ordered together") {
        groups.push_back(*make_mixed_sub_layer_group(blend(10, {{2, 0.5}, {3, 0.5}}), 0.2, 8));
        std::vector<unsigned int> extruders{3, 2, 1, 4};
        enforce_mixed_component_order(extruders, groups);
        CHECK(extruders == std::vector<unsigned int>{2, 1, 3, 4});
    }
    SECTION("three components chain") {
        MixedSubLayerGroups three{*make_mixed_sub_layer_group(blend(9, {{1, 1.}, {2, 1.}, {4, 1.}}), 0.3, 8)};
        std::vector<unsigned int> extruders{4, 2, 3, 1};
        enforce_mixed_component_order(extruders, three);
        CHECK(extruders == std::vector<unsigned int>{3, 1, 2, 4});
    }
}

TEST_CASE("A layer ends with an extruder the next layer can start with", "[MixedSubLayer]")
{
    // The hedgehog case: blends 2+4 and 3+4, with plain extruder 1 on the same layers.
    const MixedSubLayerGroups groups{*make_mixed_sub_layer_group(blend(9, {{2, 0.5}, {4, 0.5}}), 0.15, 8),
                                     *make_mixed_sub_layer_group(blend(10, {{3, 0.5}, {4, 0.5}}), 0.15, 8)};
    const std::vector<unsigned int> next{1, 2, 3, 4};
    SECTION("a free extruder moves from the front to the end") {
        // 4 was loaded but can not go first, so 1 is first only because it is free.
        std::vector<unsigned int> extruders{1, 2, 3, 4};
        end_with_next_layer_start(extruders, groups, next, groups, false);
        CHECK(extruders == std::vector<unsigned int>{2, 3, 4, 1});
    }
    SECTION("the loaded extruder stays first") {
        std::vector<unsigned int> extruders{1, 2, 3, 4};
        end_with_next_layer_start(extruders, groups, next, groups, true);
        CHECK(extruders == std::vector<unsigned int>{1, 2, 3, 4});
    }
    SECTION("a good last extruder is kept") {
        std::vector<unsigned int> extruders{2, 3, 4, 1};
        end_with_next_layer_start(extruders, groups, next, groups, false);
        CHECK(extruders == std::vector<unsigned int>{2, 3, 4, 1});
    }
    SECTION("a component below another one on this layer can not go last") {
        std::vector<unsigned int> extruders{2, 3, 4};
        end_with_next_layer_start(extruders, groups, {2, 3, 4}, groups, false);
        CHECK(extruders == std::vector<unsigned int>{2, 3, 4});
    }
    SECTION("an extruder that is not on the next layer is not moved") {
        std::vector<unsigned int> extruders{1, 2, 3, 4};
        end_with_next_layer_start(extruders, groups, {2, 3, 4}, groups, false);
        CHECK(extruders == std::vector<unsigned int>{1, 2, 3, 4});
    }
    SECTION("an extruder above another component on the next layer can not start it") {
        // 3 is free here, but on the next layer it is above 2, so 2 has to end this layer.
        const MixedSubLayerGroups next_groups{*make_mixed_sub_layer_group(blend(11, {{2, 0.5}, {3, 0.5}}), 0.15, 8)};
        std::vector<unsigned int> extruders{2, 1, 3};
        end_with_next_layer_start(extruders, {}, {2, 3}, next_groups, false);
        CHECK(extruders == std::vector<unsigned int>{1, 3, 2});
    }
    SECTION("the lowest numbered candidate is chosen and the others keep their order") {
        const MixedSubLayerGroups blend_2_4{*make_mixed_sub_layer_group(blend(9, {{2, 0.5}, {4, 0.5}}), 0.15, 8)};
        std::vector<unsigned int> extruders{5, 1, 2, 4};
        end_with_next_layer_start(extruders, blend_2_4, {1, 5, 2, 4}, blend_2_4, false);
        CHECK(extruders == std::vector<unsigned int>{5, 2, 4, 1});
    }
    SECTION("a \"don't care\" next layer moves nothing") {
        std::vector<unsigned int> extruders{1, 2, 3, 4};
        end_with_next_layer_start(extruders, groups, {0}, {}, false);
        CHECK(extruders == std::vector<unsigned int>{1, 2, 3, 4});
    }
}

TEST_CASE("Support set to a virtual extruder prints with one of its physical extruders", "[MixedSubLayer]")
{
    const VirtualExtruders ves{blend(9, {{3, 0.25}, {1, 0.75}}), blend(10, {{2, 1.0}, {7, 1.0}})};
    CHECK(support_extruder_for_virtual(9, ves, 4) == 3);   // the top component of a blend
    CHECK(support_extruder_for_virtual(10, ves, 4) == 2);  // a blend left with one usable component
    CHECK(support_extruder_for_virtual(2, ves, 4) == 0);   // a physical extruder
    CHECK(support_extruder_for_virtual(11, ves, 4) == 0);  // unknown

    VirtualExtruder gradient = blend(12, {});
    gradient.gradient = VirtualExtruderGradient{std::nullopt, std::nullopt, {{4, 1.0}, {2, 0.0}, {3, 0.5}}};
    CHECK(support_extruder_for_virtual(12, {gradient}, 4) == 2); // the first stop of a gradient
}

#include <catch2/catch_test_macros.hpp>
#include "libslic3r/libslic3r.h"

#include "libslic3r/Feature/FullSpectrum/VirtualExtruder.hpp"

#include <vector>

using namespace Slic3r;
using namespace Slic3r::FullSpectrum;

namespace {

VirtualExtruder make_gradient(std::optional<double> z_min, std::optional<double> z_max)
{
    VirtualExtruder ve;
    ve.id = 9;
    VirtualExtruderGradient gradient;
    gradient.z_min = z_min;
    gradient.z_max = z_max;
    gradient.stops = {{1, 0.0}, {2, 1.0}};
    ve.gradient = gradient;
    return ve;
}

std::vector<double> layers_0_2mm(size_t count)
{
    std::vector<double> z(count);
    for (size_t i = 0; i < count; ++i)
        z[i] = 0.2 * double(i + 1);
    return z;
}

} // namespace

TEST_CASE("Gradient with explicit range resolves every layer to a physical extruder", "[FullSpectrum]")
{
    // Object is 2 mm tall (layers at 0.2 .. 2.0), gradient only covers 0.5 .. 1.0.
    const VirtualExtruder ve = make_gradient(0.5, 1.0);
    const std::vector<double> z = layers_0_2mm(10);

    const std::vector<unsigned int> resolved = ve.resolve_all_layers(z);
    REQUIRE(resolved.size() == z.size());

    for (size_t i = 0; i < z.size(); ++i) {
        INFO("layer " << i << " z " << z[i]);
        CHECK(resolved[i] != 0);
        CHECK((resolved[i] == 1 || resolved[i] == 2));
    }

    SECTION("layers below the range hold the first stop") {
        CHECK(resolved[0] == 1); // z 0.2
        CHECK(resolved[1] == 1); // z 0.4
    }
    SECTION("layers above the range hold the last stop") {
        for (size_t i = 5; i < z.size(); ++i) { // z 1.2 .. 2.0
            INFO("layer " << i << " z " << z[i]);
            CHECK(resolved[i] == 2);
        }
    }
}

TEST_CASE("Gradient layers inside the range are unchanged by the clamping", "[FullSpectrum]")
{
    const VirtualExtruder ve = make_gradient(0.5, 1.0);
    const std::vector<double> z = layers_0_2mm(10);

    const std::vector<unsigned int> clamped = ve.resolve_all_layers(z);
    const std::vector<unsigned int> raw = ve.resolve_gradient_with_ranges(z, {{0.5, 1.0}});

    for (size_t i = 0; i < z.size(); ++i) {
        INFO("layer " << i << " z " << z[i]);
        if (z[i] >= 0.5 && z[i] <= 1.0)
            CHECK(clamped[i] == raw[i]);
        else
            CHECK(raw[i] == 0); // documents the raw behavior the clamping replaces
    }
}

TEST_CASE("Auto gradient (no explicit range) still defers to the caller", "[FullSpectrum]")
{
    const VirtualExtruder ve = make_gradient(std::nullopt, std::nullopt);
    const std::vector<unsigned int> resolved = ve.resolve_all_layers(layers_0_2mm(10));
    for (unsigned int id : resolved)
        CHECK(id == 0);
}

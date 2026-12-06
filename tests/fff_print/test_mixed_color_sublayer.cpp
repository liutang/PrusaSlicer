// Step 2 of doc/specs/mixed-color-sublayer.md: the option exists, round-trips and warns, but changes nothing yet.

#include <catch2/catch_test_macros.hpp>

#include <sstream>
#include <fstream>
#include <cstdlib>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <map>
#include <utility>
#include <catch2/catch_approx.hpp>
#include <string>
#include <vector>

#include "libslic3r/Feature/FullSpectrum/VirtualExtruder.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/libslic3r.h"

#include "test_data.hpp"

using namespace Slic3r;

namespace {

FullSpectrum::VirtualExtruder make_blend(unsigned int id)
{
    FullSpectrum::VirtualExtruder ve;
    ve.id         = id;
    ve.components = {{1, 0.5}, {2, 0.5}};
    return ve;
}

FullSpectrum::VirtualExtruder make_gradient(unsigned int id)
{
    FullSpectrum::VirtualExtruder   ve;
    FullSpectrum::VirtualExtruderGradient gradient;
    ve.id          = id;
    gradient.stops = {{1, 0.0}, {2, 1.0}};
    ve.gradient    = gradient;
    return ve;
}

// One 20 mm cube printed with extruder `object_extruder` on a two-extruder printer.
void init_blend_print(Print &print, Model &model, const DynamicPrintConfig &config_in,
                      FullSpectrum::VirtualExtruders virtual_extruders, int object_extruder)
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({{"nozzle_diameter", "0.4, 0.4"}, {"skirts", 0}, {"use_relative_e_distances", "1"}});
    config.apply(config_in);

    ModelObject *object = model.add_object();
    object->name        = "cube";
    object->add_volume(Test::mesh(Test::TestMesh::cube_20x20x20));
    object->add_instance();
    object->config.set("extruder", object_extruder);
    model.virtual_extruders = std::move(virtual_extruders);
    model.center_instances_around_point({100, 100});
    object->ensure_on_bed();

    print.apply(model, config);
}

std::vector<std::string> validate_warnings(Print &print)
{
    std::vector<std::string> warnings;
    const std::string        error = print.validate(&warnings);
    INFO("validate error: " << error);
    REQUIRE(error.empty());
    return warnings;
}

size_t count_sublayer_warnings(const std::vector<std::string> &warnings)
{
    size_t count = 0;
    for (const std::string &warning : warnings)
        if (warning.find("Mixed color sublayer") != std::string::npos)
            ++count;
    return count;
}

} // namespace

TEST_CASE("Mixed color sublayer option defaults to off and round-trips", "[MixedColorSublayer]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    REQUIRE(config.has("mixed_color_sublayer"));
    CHECK(config.opt_bool("mixed_color_sublayer") == false);

    config.set_deserialize_strict({{"mixed_color_sublayer", "1"}});
    const std::string serialized = config.opt_serialize("mixed_color_sublayer");
    CHECK(serialized == "1");

    DynamicPrintConfig loaded = DynamicPrintConfig::full_print_config();
    loaded.set_deserialize_strict({{"mixed_color_sublayer", serialized}});
    CHECK(loaded.opt_bool("mixed_color_sublayer") == true);
}

TEST_CASE("Blend helpers tell blends from gradients", "[MixedColorSublayer]")
{
    CHECK_FALSE(FullSpectrum::has_blend_virtual_extruder({}));
    CHECK(FullSpectrum::has_blend_virtual_extruder({make_blend(3)}));
    CHECK_FALSE(FullSpectrum::has_blend_virtual_extruder({make_gradient(3)}));
    CHECK(FullSpectrum::has_gradient_virtual_extruder({make_blend(3), make_gradient(4)}));
    CHECK_FALSE(FullSpectrum::has_gradient_virtual_extruder({make_blend(3)}));
}

TEST_CASE("Mixed color sublayer validation warnings", "[MixedColorSublayer]")
{
    SECTION("wipe tower on with the option on warns and still validates (AT8)") {
        Print              print;
        Model              model;
        DynamicPrintConfig config;
        config.set_deserialize_strict({{"wipe_tower", "1"}, {"mixed_color_sublayer", "1"}});
        init_blend_print(print, model, config, {make_blend(3)}, 3);
        CHECK(count_sublayer_warnings(validate_warnings(print)) == 1);
    }
    SECTION("the option off gives no warning") {
        Print              print;
        Model              model;
        DynamicPrintConfig config;
        config.set_deserialize_strict({{"wipe_tower", "1"}, {"mixed_color_sublayer", "0"}});
        init_blend_print(print, model, config, {make_blend(3)}, 3);
        CHECK(count_sublayer_warnings(validate_warnings(print)) == 0);
    }
    SECTION("no blend in the project gives no warning") {
        Print              print;
        Model              model;
        DynamicPrintConfig config;
        config.set_deserialize_strict({{"wipe_tower", "1"}, {"mixed_color_sublayer", "1"}});
        init_blend_print(print, model, config, {}, 1);
        CHECK(count_sublayer_warnings(validate_warnings(print)) == 0);
    }
    SECTION("a gradient next to a blend warns") {
        Print              print;
        Model              model;
        DynamicPrintConfig config;
        config.set_deserialize_strict({{"wipe_tower", "0"}, {"mixed_color_sublayer", "1"}});
        init_blend_print(print, model, config, {make_blend(3), make_gradient(4)}, 3);
        CHECK(count_sublayer_warnings(validate_warnings(print)) == 1);
    }
}

namespace {

// One sublayer pass as written in the G-code: ;MIXED_SUBLAYER ... ;MIXED_SUBLAYER_END.
struct Pass
{
    unsigned int component = 0; // 1-based
    double       z         = 0.;
    double       height    = 0.;
    double       e         = 0.; // extruded length, relative E
    size_t       moves     = 0;
};

// Per nominal layer Z (from ;Z:), its passes in order, the tools picked and every extruding move's Z.
struct GcodeLayer
{
    std::vector<Pass>         passes;
    std::vector<unsigned int> toolchanges;
    std::vector<double>       extrusion_z;
    double                    e = 0.;
};

std::map<double, GcodeLayer> read_layers(const std::string &gcode)
{
    std::map<double, GcodeLayer> layers;
    std::istringstream      in(gcode);
    std::string             line;
    GcodeLayer                  *layer = nullptr;
    Pass                   *pass  = nullptr;
    double                  z     = 0.;
    auto word = [](const std::string &l, char c, double &value) {
        for (size_t i = l.find(' '); i != std::string::npos && i + 1 < l.size(); i = l.find(' ', i + 1))
            if (l[i + 1] == c) { value = std::stod(l.substr(i + 2)); return true; }
        return false;
    };
    while (std::getline(in, line)) {
        if (line.rfind(";Z:", 0) == 0) {
            layer = &layers[std::round(std::stod(line.substr(3)) * 1000.) / 1000.];
            pass  = nullptr;
        } else if (layer == nullptr) {
            continue;
        } else if (line.rfind(";MIXED_SUBLAYER_END", 0) == 0) {
            pass = nullptr;
        } else if (line.rfind(";MIXED_SUBLAYER ", 0) == 0) {
            Pass p;
            unsigned int virtual_id;
            REQUIRE(std::sscanf(line.c_str(), ";MIXED_SUBLAYER virtual=%u component=%u z=%lf height=%lf", &virtual_id, &p.component, &p.z, &p.height) == 4);
            layer->passes.push_back(p);
            pass = &layer->passes.back();
        } else if (line.size() >= 2 && line[0] == 'T' && std::isdigit(line[1])) {
            layer->toolchanges.push_back(unsigned(std::stoul(line.substr(1))));
        } else if (line.rfind("G1 ", 0) == 0) {
            const std::string cmd = line.substr(0, line.find(';'));
            double value;
            if (word(cmd, 'Z', value))
                z = value;
            double e;
            if ((cmd.find(" X") != std::string::npos || cmd.find(" Y") != std::string::npos) && word(cmd, 'E', e) && e > 0.) {
                layer->e += e;
                layer->extrusion_z.push_back(z);
                if (pass != nullptr) {
                    pass->e += e;
                    ++pass->moves;
                }
            }
        }
    }
    return layers;
}

// A 20 mm cube printed with blend 3 on a two-extruder printer, 0.2 mm layers.
std::string slice_blend_cube(bool sublayer, FullSpectrum::VirtualExtruders virtual_extruders, const char *nozzles = "0.4, 0.4",
                             unsigned int object_extruder = 3)
{
    Print              print;
    Model              model;
    DynamicPrintConfig config;
    config.set_deserialize_strict({{"nozzle_diameter", nozzles}, {"layer_height", "0.2"}, {"first_layer_height", "0.2"},
                                   {"mixed_color_sublayer", sublayer ? "1" : "0"}, {"wipe_tower", "0"}, {"gcode_comments", "0"}});
    init_blend_print(print, model, config, std::move(virtual_extruders), object_extruder);
    validate_warnings(print);
    return Test::gcode(print);
}

FullSpectrum::VirtualExtruder blend_75_25(unsigned int id)
{
    FullSpectrum::VirtualExtruder ve;
    ve.id         = id;
    ve.components = {{1, 0.75}, {2, 0.25}};
    return ve;
}

} // namespace

TEST_CASE("Mixed color sublayer off keeps alternating whole layers (AT1)", "[MixedColorSublayer]")
{
    const std::string gcode = slice_blend_cube(false, {blend_75_25(3)});
    REQUIRE(! gcode.empty());
    CHECK(gcode.find(";MIXED_SUBLAYER") == std::string::npos);
    for (const auto &[z, layer] : read_layers(gcode))
        CHECK(layer.toolchanges.size() <= 1); // one tool per layer
}

TEST_CASE("Mixed color sublayer splits a 75/25 blend into two passes", "[MixedColorSublayer]")
{
    const std::string             gcode  = slice_blend_cube(true, {blend_75_25(3)});
    if (const char *dump = std::getenv("SUBLAYER_TEST_DUMP")) { std::ofstream(dump) << gcode; }
    const std::map<double, GcodeLayer> layers = read_layers(gcode);
    REQUIRE(layers.size() == 100);

    SECTION("layer 0 is not split (AT4)") {
        CHECK(layers.begin()->second.passes.empty());
    }
    SECTION("layer index 3: two passes at the right Z with flow 3:1 (AT2)") {
        const GcodeLayer &layer = layers.at(0.8);
        std::vector<Pass> low, high;
        for (const Pass &pass : layer.passes)
            (pass.component == 1 ? low : high).push_back(pass);
        REQUIRE(! low.empty());
        REQUIRE(! high.empty());
        double e_low = 0., e_high = 0.;
        for (const Pass &pass : low) {
            CHECK(pass.z == Catch::Approx(0.75).margin(1e-4));
            CHECK(pass.height == Catch::Approx(0.15).margin(1e-4));
            e_low += pass.e;
        }
        for (const Pass &pass : high) {
            CHECK(pass.z == Catch::Approx(0.80).margin(1e-4));
            CHECK(pass.height == Catch::Approx(0.05).margin(1e-4));
            e_high += pass.e;
        }
        CHECK(e_low / e_high == Catch::Approx(3.).epsilon(0.01));
    }
    SECTION("every split layer: heights sum to the layer, order is ascending, Z never drops (AT3, AT5, AT6)") {
        double previous_top = 0.;
        for (auto it = std::next(layers.begin()); it != layers.end(); ++it) {
            const auto &[z, layer] = *it;
            INFO("layer z " << z);
            REQUIRE(layer.passes.size() >= 2);
            double low_height = 0., high_height = 0.;
            for (const Pass &pass : layer.passes)
                (pass.component == 1 ? low_height : high_height) = pass.height;
            CHECK(low_height + high_height == Catch::Approx(0.2).margin(1e-4));
            for (size_t i = 1; i < layer.passes.size(); ++i)
                CHECK(layer.passes[i - 1].component <= layer.passes[i].component);
            CHECK(layer.toolchanges.size() <= 2);
            for (double ez : layer.extrusion_z) {
                CHECK(ez >= previous_top - 1e-4);
                CHECK(ez > z - 0.2 + 1e-4);
                CHECK(ez <= z + 1e-4);
                previous_top = std::max(previous_top, ez);
            }
        }
    }
    SECTION("total material per layer matches the whole-layer print (AT3)") {
        const std::map<double, GcodeLayer> off = read_layers(slice_blend_cube(false, {blend_75_25(3)}));
        for (const double z : {0.8, 5.0, 19.8}) {
            INFO("layer z " << z);
            CHECK(layers.at(z).e == Catch::Approx(off.at(z).e).epsilon(0.01));
        }
    }
}

TEST_CASE("Mixed color sublayer with three equal components (AT7)", "[MixedColorSublayer]")
{
    FullSpectrum::VirtualExtruder ve;
    ve.id         = 4;
    ve.components = {{1, 1.}, {2, 1.}, {3, 1.}};
    const std::map<double, GcodeLayer> layers = read_layers(slice_blend_cube(true, {ve}, "0.4, 0.4, 0.4", 4));
    const GcodeLayer &layer = layers.at(1.0);
    std::map<unsigned int, double> heights, e;
    for (const Pass &pass : layer.passes) {
        heights[pass.component] = pass.height;
        e[pass.component] += pass.e;
    }
    REQUIRE(heights.size() == 3);
    double sum = 0.;
    for (const auto &[component, height] : heights) {
        CHECK(height == Catch::Approx(0.2 / 3.).margin(1e-4));
        sum += height;
    }
    CHECK(sum == Catch::Approx(0.2).margin(1e-4));
    CHECK(e[1] == Catch::Approx(e[2]).epsilon(0.01));
    CHECK(e[2] == Catch::Approx(e[3]).epsilon(0.01));
}

TEST_CASE("Mixed color sublayer gives blend regions their top component (spec 5.2)", "[MixedColorSublayer]")
{
    auto regions = [](bool sublayer, bool with_modifier) {
        Print              print;
        Model              model;
        DynamicPrintConfig config;
        config.set_deserialize_strict({{"mixed_color_sublayer", sublayer ? "1" : "0"}});
        init_blend_print(print, model, config, {blend_75_25(3)}, 3);
        if (with_modifier) {
            ModelVolume *modifier = model.objects.front()->add_volume(Test::mesh(Test::TestMesh::cube_20x20x20, Vec3d::Zero(), 0.5),
                                                                      ModelVolumeType::PARAMETER_MODIFIER);
            modifier->config.set_deserialize_strict("fill_density", "50%");
            DynamicPrintConfig full = DynamicPrintConfig::full_print_config();
            full.set_deserialize_strict({{"nozzle_diameter", "0.4, 0.4"}, {"skirts", 0}, {"use_relative_e_distances", "1"},
                                         {"mixed_color_sublayer", sublayer ? "1" : "0"}});
            print.apply(model, full);
        }
        std::vector<std::pair<int, std::optional<unsigned int>>> out; // perimeter extruder, source blend
        for (const PrintRegion &region : print.objects().front()->all_regions())
            if (region.source_virtual_extruder_id())
                out.emplace_back(region.config().perimeter_extruder.value, region.source_virtual_extruder_id());
        return out;
    };
    SECTION("off: the region keeps the virtual id") {
        for (const auto &[perimeter, source] : regions(false, false))
            CHECK(perimeter == 3);
    }
    SECTION("on: the region uses extruder 2 and remembers blend 3") {
        const auto out = regions(true, false);
        REQUIRE(! out.empty());
        for (const auto &[perimeter, source] : out) {
            CHECK(perimeter == 2);
            CHECK(source == 3u);
        }
    }
    SECTION("on: a modifier that only changes infill stays part of the blend") {
        const auto out = regions(true, true);
        REQUIRE(out.size() >= 2);
        for (const auto &[perimeter, source] : out) {
            CHECK(perimeter == 2);
            CHECK(source == 3u);
        }
    }
}

TEST_CASE("Mixed color sublayer warns about nozzles and thin sublayers", "[MixedColorSublayer]")
{
    auto warnings_for = [](const char *nozzles, const char *layer_height) {
        Print              print;
        Model              model;
        DynamicPrintConfig config;
        config.set_deserialize_strict({{"nozzle_diameter", nozzles}, {"layer_height", layer_height}, {"min_layer_height", "0.07, 0.07"},
                                       {"mixed_color_sublayer", "1"}, {"wipe_tower", "0"}});
        init_blend_print(print, model, config, {blend_75_25(3)}, 3);
        return validate_warnings(print);
    };
    auto contains = [](const std::vector<std::string> &warnings, const char *text) {
        return std::any_of(warnings.begin(), warnings.end(), [text](const std::string &w) { return w.find(text) != std::string::npos; });
    };
    CHECK(contains(warnings_for("0.4, 0.6", "0.3"), "different nozzle diameters"));
    CHECK_FALSE(contains(warnings_for("0.4, 0.4", "0.3"), "different nozzle diameters"));
    CHECK(contains(warnings_for("0.4, 0.4", "0.2"), "minimum layer height")); // 0.05 mm < 0.07 mm
    CHECK_FALSE(contains(warnings_for("0.4, 0.4", "0.3"), "minimum layer height")); // 0.075 mm
}

TEST_CASE("Mixed color sublayer ends a layer with an extruder the next one can start with", "[MixedColorSublayer]")
{
    // A blend of extruders 2 and 3 beside a plain cube on extruder 1, the hedgehog case. Every layer ending with the
    // blend's top component 3 would make every layer start with a tool change, as 3 can not print first.
    Print              print;
    Model              model;
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({{"nozzle_diameter", "0.4, 0.4, 0.4"}, {"layer_height", "0.2"}, {"first_layer_height", "0.2"},
                                   {"mixed_color_sublayer", "1"}, {"wipe_tower", "0"}, {"skirts", "0"},
                                   {"use_relative_e_distances", "1"}});
    FullSpectrum::VirtualExtruder ve;
    ve.id         = 4;
    ve.components = {{2, 0.5}, {3, 0.5}};
    for (const auto &[extruder, x] : std::vector<std::pair<int, double>>{{4, 80.}, {1, 120.}}) {
        ModelObject *object = model.add_object();
        object->name        = "cube";
        object->add_volume(Test::mesh(Test::TestMesh::cube_20x20x20));
        object->add_instance()->set_offset(Vec3d(x, 100., 0.));
        object->config.set("extruder", extruder);
    }
    model.virtual_extruders = {ve};
    for (ModelObject *object : model.objects)
        object->ensure_on_bed();
    print.apply(model, config);
    validate_warnings(print);
    const std::map<double, GcodeLayer> layers = read_layers(Test::gcode(print));
    REQUIRE(layers.size() > 50);

    // All three tools print on every split layer. The loaded tool gets no T line if it prints first, so a layer has three
    // T lines if it starts with a tool change, two if not. A layer that starts with one ends with extruder 1, so the
    // next one starts without one: the counts alternate instead of being three on every layer.
    std::vector<size_t> toolchanges;
    for (const auto &[z, layer] : layers)
        toolchanges.push_back(layer.toolchanges.size());
    size_t total = 0;
    for (size_t i = 2; i + 1 < toolchanges.size(); ++i) {
        INFO("layer " << i << " and the next have " << toolchanges[i] << " and " << toolchanges[i + 1] << " tool changes");
        CHECK(toolchanges[i] + toolchanges[i + 1] <= 5);
        total += toolchanges[i];
    }
    CHECK(total < 3 * (toolchanges.size() - 3));
    // Every split layer still prints the blend low to high.
    for (auto it = std::next(layers.begin()); it != layers.end(); ++it)
        for (size_t i = 1; i < it->second.passes.size(); ++i)
            CHECK(it->second.passes[i - 1].component <= it->second.passes[i].component);
}

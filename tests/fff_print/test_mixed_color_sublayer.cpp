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
#include <set>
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

TEST_CASE("Support set to a mixed filament prints with its top component (Q2)", "[MixedColorSublayer]")
{
    for (const bool sublayer : {false, true})
        for (const char *key : {"support_material_extruder", "support_material_interface_extruder"}) {
            INFO("mixed color sublayer " << sublayer << ", " << key << " = 3 (blend of 1 and 2)");
            Print              print;
            Model              model;
            DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
            config.set_deserialize_strict({{"nozzle_diameter", "0.4, 0.4"}, {"layer_height", "0.2"}, {"first_layer_height", "0.2"},
                                           {"mixed_color_sublayer", sublayer ? "1" : "0"}, {"wipe_tower", "0"}, {"skirts", "0"},
                                           {"use_relative_e_distances", "1"}, {"support_material", "1"},
                                           {"support_material_interface_layers", "2"}, {"support_material_extruder", "1"},
                                           {"support_material_interface_extruder", "1"}});
            config.set_deserialize_strict(key, "3");
            ModelObject *object = model.add_object();
            object->name        = "overhang";
            object->add_volume(Test::mesh(Test::TestMesh::overhang));
            object->add_instance();
            object->config.set("extruder", 1);
            model.virtual_extruders = {blend_75_25(3)};
            model.center_instances_around_point({100, 100});
            object->ensure_on_bed();
            print.apply(model, config);

            const std::vector<std::string> warnings = validate_warnings(print);
            CHECK(std::count_if(warnings.begin(), warnings.end(), [](const std::string &w) {
                      return w.find("is set to mixed filament 3") != std::string::npos && w.find("with extruder 2") != std::string::npos; }) == 1);

            const bool interface = std::string(key) == "support_material_interface_extruder";
            std::istringstream in(Test::gcode(print));
            std::string        line, type;
            unsigned int       tool = 0;
            std::set<unsigned int> tools;
            while (std::getline(in, line)) {
                if (line.rfind(";TYPE:", 0) == 0)
                    type = line.substr(6);
                else if (line.size() >= 2 && line[0] == 'T' && std::isdigit(line[1]))
                    tool = unsigned(std::stoul(line.substr(1)));
                else if (line.rfind("G1 ", 0) == 0 && line.find(" E") != std::string::npos &&
                         (line.find(" X") != std::string::npos || line.find(" Y") != std::string::npos) &&
                         type == (interface ? "Support material interface" : "Support material"))
                    tools.insert(tool);
            }
            CHECK(tools == std::set<unsigned int>{1}); // 0-based: extruder 2
        }
}

TEST_CASE("Mixed color sublayer follows a variable layer height (Q4)", "[MixedColorSublayer]")
{
    // A 50/50 blend on a 20 mm cube: 0.2 mm layers below 10 mm, 0.1 mm layers above.
    Print              print;
    Model              model;
    DynamicPrintConfig config;
    config.set_deserialize_strict({{"layer_height", "0.2"}, {"first_layer_height", "0.2"}, {"mixed_color_sublayer", "1"},
                                   {"wipe_tower", "0"}, {"min_layer_height", "0.07, 0.07"}});
    FullSpectrum::VirtualExtruder ve;
    ve.id         = 3;
    ve.components = {{1, 0.5}, {2, 0.5}};
    init_blend_print(print, model, config, {ve}, 3);
    model.objects.front()->layer_height_profile.set({0.0, 0.2, 9.8, 0.2, 10.0, 0.1, 20.0, 0.1});
    print.apply(model, print.full_print_config());

    SECTION("the thin sublayer warning uses the thinnest layer") {
        auto thin_warnings = [](const std::vector<std::string> &warnings) {
            return std::count_if(warnings.begin(), warnings.end(), [](const std::string &w) {
                return w.find("prints 0.050 mm sublayers") != std::string::npos; });
        };
        CHECK(thin_warnings(validate_warnings(print)) == 1);
        // The nominal 0.2 mm layers alone give 0.1 mm sublayers, above the minimum.
        model.objects.front()->layer_height_profile.clear();
        print.apply(model, print.full_print_config());
        CHECK(thin_warnings(validate_warnings(print)) == 0);
    }
    SECTION("every split layer splits its own height") {
        validate_warnings(print);
        const std::map<double, GcodeLayer> layers = read_layers(Test::gcode(print));
        size_t thin = 0, thick = 0;
        double previous_z = 0.;
        for (const auto &[z, layer] : layers) {
            const double height = z - previous_z;
            previous_z          = z;
            if (layer.passes.empty())
                continue;
            INFO("layer z " << z << ", height " << height);
            // A pass can carry several markers (one per extrusion collection); they agree on Z and height.
            for (const Pass &pass : layer.passes) {
                CHECK(pass.height == Catch::Approx(height / 2.).margin(1e-3));
                CHECK(pass.z == Catch::Approx(pass.component == 1 ? z - height / 2. : z).margin(1e-3));
            }
            CHECK(layer.passes.front().component == 1);
            CHECK(layer.passes.back().component == 2);
            (height < 0.15 ? thin : thick) += 1;
        }
        CHECK(thick > 10);
        CHECK(thin > 10);
    }
}

namespace {

// Filament per tool from the footer ("; filament used [mm] = a, b") and from the extruding moves.
std::vector<double> footer_filament_mm(const std::string &gcode)
{
    std::vector<double> used;
    const std::string   key = "; filament used [mm] = ";
    const size_t        at  = gcode.find(key);
    if (at == std::string::npos)
        return used;
    std::istringstream in(gcode.substr(at + key.size(), gcode.find('\n', at) - at - key.size()));
    for (std::string value; std::getline(in, value, ',');)
        used.push_back(std::stod(value));
    return used;
}

std::vector<double> extruded_mm_per_tool(const std::string &gcode, size_t num_tools)
{
    std::vector<double> used(num_tools, 0.);
    std::istringstream  in(gcode);
    int                 tool = -1;
    for (std::string line; std::getline(in, line);) {
        line = line.substr(0, line.find(';'));
        const size_t start = line.find_first_not_of(' ');
        if (start == std::string::npos)
            continue;
        line = line.substr(start);
        if (line.size() >= 2 && line[0] == 'T' && std::isdigit(line[1])) {
            tool = std::stoi(line.substr(1));
        } else if (tool >= 0 && tool < int(num_tools) && (line.rfind("G1 ", 0) == 0 || line.rfind("G2 ", 0) == 0 || line.rfind("G3 ", 0) == 0) &&
                   (line.find(" X") != std::string::npos || line.find(" Y") != std::string::npos)) {
            if (const size_t e = line.find(" E"); e != std::string::npos)
                if (const double value = std::stod(line.substr(e + 2)); value > 0.)
                    used[tool] += value;
        }
    }
    return used;
}

} // namespace

TEST_CASE("Mixed color sublayer footer filament matches the extrusions (AT9)", "[MixedColorSublayer]")
{
    for (const bool wipe_tower : {false, true}) {
        auto slice = [wipe_tower](bool sublayer) {
            Print              print;
            Model              model;
            DynamicPrintConfig config;
            config.set_deserialize_strict({{"layer_height", "0.2"}, {"first_layer_height", "0.2"}, {"mixed_color_sublayer", sublayer ? "1" : "0"},
                                           {"wipe_tower", wipe_tower ? "1" : "0"}});
            init_blend_print(print, model, config, {blend_75_25(3)}, 3);
            validate_warnings(print);
            return Test::gcode(print);
        };
        INFO("wipe tower " << wipe_tower);
        const std::string         on     = slice(true);
        const std::vector<double> footer = footer_filament_mm(on);
        const std::vector<double> moves  = extruded_mm_per_tool(on, 2);
        REQUIRE(footer.size() == 2);
        for (size_t i = 0; i < 2; ++i) {
            INFO("extruder " << i + 1);
            CHECK(footer[i] == Catch::Approx(moves[i]).margin(0.05 * 2));
        }
        if (! wipe_tower) {
            // The same object volume either way: splitting a layer does not add or lose filament.
            const std::vector<double> off = footer_filament_mm(slice(false));
            REQUIRE(off.size() == 2);
            CHECK(footer[0] + footer[1] == Catch::Approx(off[0] + off[1]).epsilon(0.02));
            // And the 75/25 blend shows up as roughly 3:1 per extruder.
            CHECK(footer[0] / (footer[0] + footer[1]) == Catch::Approx(0.75).margin(0.03));
        }
    }
}

namespace {

// A 50/50 blend cube with sublayers on, plus extra settings.
std::string slice_blend_cube_with(const std::vector<std::pair<std::string, std::string>> &extra)
{
    Print              print;
    Model              model;
    DynamicPrintConfig config;
    config.set_deserialize_strict({{"layer_height", "0.2"}, {"first_layer_height", "0.2"}, {"mixed_color_sublayer", "1"}, {"wipe_tower", "0"}});
    for (const auto &[key, value] : extra)
        config.set_deserialize_strict(key, value);
    init_blend_print(print, model, config, {make_blend(3)}, 3);
    validate_warnings(print);
    return Test::gcode(print);
}

// Highest feedrate of an extruding move inside each component's passes, over the whole print.
std::map<unsigned int, double> max_pass_feedrate(const std::string &gcode)
{
    std::map<unsigned int, double> out;
    std::istringstream             in(gcode);
    unsigned int                   component = 0;
    double                         f         = 0.;
    for (std::string line; std::getline(in, line);) {
        if (line.rfind(";MIXED_SUBLAYER_END", 0) == 0) {
            component = 0;
            continue;
        }
        unsigned int virtual_id;
        double       z, h;
        if (std::sscanf(line.c_str(), ";MIXED_SUBLAYER virtual=%u component=%u z=%lf height=%lf", &virtual_id, &component, &z, &h) == 4)
            continue;
        const std::string cmd = line.substr(0, line.find(';'));
        if (cmd.rfind("G1 ", 0) != 0)
            continue;
        if (const size_t at = cmd.find(" F"); at != std::string::npos)
            f = std::stod(cmd.substr(at + 2));
        const size_t e = cmd.find(" E");
        if (component != 0 && e != std::string::npos && std::stod(cmd.substr(e + 2)) > 0. &&
            (cmd.find(" X") != std::string::npos || cmd.find(" Y") != std::string::npos))
            out[component] = std::max(out[component], f);
    }
    return out;
}

double footer_total(const std::string &gcode)
{
    double total = 0.;
    for (double mm : footer_filament_mm(gcode))
        total += mm;
    return total;
}

} // namespace

TEST_CASE("Mixed color sublayer passes go through cooling and the pressure equalizer", "[MixedColorSublayer]")
{
    const std::string                    plain        = slice_blend_cube_with({{"cooling", "0"}});
    const std::map<double, GcodeLayer>   plain_layers = read_layers(plain);
    const std::map<unsigned int, double> plain_f      = max_pass_feedrate(plain);
    REQUIRE(plain_f.size() == 2);

    auto same_passes = [&plain_layers](const std::string &gcode) {
        const std::map<double, GcodeLayer> layers = read_layers(gcode);
        REQUIRE(layers.size() == plain_layers.size());
        for (auto it = layers.begin(), it_plain = plain_layers.begin(); it != layers.end(); ++it, ++it_plain) {
            INFO("layer z " << it->first);
            REQUIRE(it->second.passes.size() == it_plain->second.passes.size());
            for (size_t i = 0; i < it->second.passes.size(); ++i) {
                CHECK(it->second.passes[i].component == it_plain->second.passes[i].component);
                CHECK(it->second.passes[i].z == Catch::Approx(it_plain->second.passes[i].z).margin(1e-4));
                CHECK(it->second.passes[i].moves > 0);
            }
            // Extrusions stay at the passes' Z (the equalizer may split moves, so compare the heights, not the moves).
            auto heights = [](const std::vector<double> &zs) {
                std::set<long> out;
                for (double z : zs)
                    out.insert(std::lround(z * 1000.));
                return out;
            };
            CHECK(heights(it->second.extrusion_z) == heights(it_plain->second.extrusion_z));
        }
    };

    SECTION("cooling slows down both components' passes and keeps them in place") {
        // Every layer is far below the slowdown time, so every extruder on it is slowed down.
        const std::string cooled = slice_blend_cube_with({{"cooling", "1"}, {"slowdown_below_layer_time", "300"}, {"min_print_speed", "5"},
                                                          {"fan_below_layer_time", "300"}});
        same_passes(cooled);
        const std::map<unsigned int, double> cooled_f = max_pass_feedrate(cooled);
        REQUIRE(cooled_f.size() == 2);
        for (const auto &[component, f] : cooled_f) {
            INFO("component " << component);
            CHECK(f < plain_f.at(component));
        }
    }
    SECTION("the pressure equalizer keeps the passes and the filament") {
        const std::string equalized = slice_blend_cube_with({{"cooling", "0"}, {"max_volumetric_extrusion_rate_slope_positive", "2"},
                                                             {"max_volumetric_extrusion_rate_slope_negative", "2"}});
        same_passes(equalized);
        CHECK(footer_total(equalized) == Catch::Approx(footer_total(plain)).epsilon(0.005));
    }
}

namespace {

// "; estimated printing time (normal mode) = 1h 2m 3s" in seconds, or -1.
double footer_time_s(const std::string &gcode)
{
    const std::string key = "; estimated printing time (normal mode) = ";
    const size_t      at  = gcode.find(key);
    if (at == std::string::npos)
        return -1.;
    std::istringstream in(gcode.substr(at + key.size(), gcode.find('\n', at) - at - key.size()));
    double             total = 0.;
    for (std::string part; in >> part;) {
        const double value = std::stod(part.substr(0, part.size() - 1));
        switch (part.back()) {
        case 'd': total += value * 86400.; break;
        case 'h': total += value * 3600.; break;
        case 'm': total += value * 60.; break;
        case 's': total += value; break;
        }
    }
    return total;
}

int footer_toolchanges(const std::string &gcode)
{
    const std::string key = "; total toolchanges = ";
    const size_t      at  = gcode.find(key);
    return at == std::string::npos ? 0 : std::stoi(gcode.substr(at + key.size()));
}

} // namespace

TEST_CASE("Mixed color sublayer counts and times every toolchange", "[MixedColorSublayer]")
{
    const std::string fast = slice_blend_cube_with({{"cooling", "0"}, {"filament_load_time", "0, 0"}, {"filament_unload_time", "0, 0"}});
    const std::string slow = slice_blend_cube_with({{"cooling", "0"}, {"filament_load_time", "4, 4"}, {"filament_unload_time", "6, 6"}});

    // The footer counts every T on the layers; the one selecting the starting tool comes before the first layer.
    size_t t_lines = 0;
    for (const auto &[z, layer] : read_layers(fast))
        t_lines += layer.toolchanges.size();
    const int toolchanges = footer_toolchanges(fast);
    CHECK(toolchanges > 150); // two passes on each of ~100 layers
    CHECK(size_t(toolchanges) == t_lines);
    CHECK(footer_toolchanges(slow) == toolchanges);

    // Every one of them costs its unload + load time in the estimate (the first T loads without an unload).
    const double extra = footer_time_s(slow) - footer_time_s(fast);
    CHECK(extra == Catch::Approx(10. * toolchanges).margin(10. + 1.));
}

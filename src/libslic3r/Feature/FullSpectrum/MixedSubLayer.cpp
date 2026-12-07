#include "MixedSubLayer.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <map>
#include <queue>
#include <set>
#include <utility>

namespace Slic3r::FullSpectrum {

std::optional<size_t> MixedSubLayerGroup::component_index(unsigned int extruder_id_0based) const
{
    const auto it = std::find(components.begin(), components.end(), extruder_id_0based);
    if (it == components.end())
        return std::nullopt;
    return size_t(it - components.begin());
}

double MixedSubLayerGroup::flow_ratio(size_t i) const
{
    assert(i < sub_heights.size() && layer_height > 0.);
    return sub_heights[i] / layer_height;
}

double MixedSubLayerGroup::sub_layer_top_z(double print_z, size_t i) const
{
    assert(i < sub_heights.size());
    // The top sublayer ends exactly at print_z, without summing rounding error.
    if (i + 1 == sub_heights.size())
        return print_z;
    double z = print_z - layer_height;
    for (size_t k = 0; k <= i; ++k)
        z += sub_heights[k];
    return z;
}

std::optional<MixedSubLayerGroup> make_mixed_sub_layer_group(
    const VirtualExtruder &virtual_extruder, double layer_height, unsigned int num_physical_extruders)
{
    if (virtual_extruder.type() != VirtualExtruder::Type::Blend || !(layer_height > 0.))
        return std::nullopt;

    // 1-based physical id -> summed ratio; std::map keeps the ids ascending.
    std::map<unsigned int, double> ratios;
    for (const VirtualExtruderComponent &component : virtual_extruder.components)
        if (component.extruder_id >= 1 && component.extruder_id <= num_physical_extruders
            && std::isfinite(component.ratio) && component.ratio > 0.)
            ratios[component.extruder_id] += component.ratio;
    if (ratios.size() < 2)
        return std::nullopt;

    double total = 0.;
    for (const auto &[id, ratio] : ratios)
        total += ratio;

    MixedSubLayerGroup group;
    group.virtual_extruder_id = virtual_extruder.id;
    group.layer_height        = layer_height;
    for (const auto &[id, ratio] : ratios) {
        group.components.push_back(id - 1);
        group.sub_heights.push_back(layer_height * ratio / total);
    }
    return group;
}

unsigned int sublayer_top_component(unsigned int virtual_extruder_id,
    const VirtualExtruders &virtual_extruders, unsigned int num_physical_extruders)
{
    if (virtual_extruder_id <= num_physical_extruders)
        return 0;
    for (const VirtualExtruder &virtual_extruder : virtual_extruders)
        if (virtual_extruder.id == virtual_extruder_id) {
            // The layer height does not change the components, any positive value will do.
            const std::optional<MixedSubLayerGroup> group = make_mixed_sub_layer_group(virtual_extruder, 1., num_physical_extruders);
            return group ? group->top_component() + 1 : 0;
        }
    return 0;
}

unsigned int support_extruder_for_virtual(unsigned int virtual_extruder_id,
    const VirtualExtruders &virtual_extruders, unsigned int num_physical_extruders)
{
    if (virtual_extruder_id <= num_physical_extruders)
        return 0;
    auto valid = [num_physical_extruders](unsigned int id) { return id >= 1 && id <= num_physical_extruders; };
    for (const VirtualExtruder &virtual_extruder : virtual_extruders) {
        if (virtual_extruder.id != virtual_extruder_id)
            continue;
        if (virtual_extruder.type() == VirtualExtruder::Type::Gradient) {
            const VirtualExtruderGradientStop *first = nullptr;
            for (const VirtualExtruderGradientStop &stop : virtual_extruder.gradient->stops)
                if (valid(stop.extruder_id) && (first == nullptr || stop.position < first->position))
                    first = &stop;
            return first ? first->extruder_id : 0;
        }
        if (const unsigned int top = sublayer_top_component(virtual_extruder_id, virtual_extruders, num_physical_extruders); top != 0)
            return top;
        // A blend left with a single usable component.
        unsigned int highest = 0;
        for (const VirtualExtruderComponent &component : virtual_extruder.components)
            if (valid(component.extruder_id) && component.ratio > 0.)
                highest = std::max(highest, component.extruder_id);
        return highest;
    }
    return 0;
}

const MixedSubLayerGroup *find_mixed_sub_layer_group(const MixedSubLayerGroups &groups, unsigned int virtual_extruder_id)
{
    for (const MixedSubLayerGroup &group : groups)
        if (group.virtual_extruder_id == virtual_extruder_id)
            return &group;
    return nullptr;
}

const MixedSubLayerGroup *find_mixed_sub_layer_group(
    const MixedSubLayerGroups &groups, unsigned int virtual_extruder_id, double layer_height)
{
    for (const MixedSubLayerGroup &group : groups)
        if (group.virtual_extruder_id == virtual_extruder_id && std::abs(group.layer_height - layer_height) < 1e-6)
            return &group;
    return nullptr;
}

void enforce_mixed_component_order(std::vector<unsigned int> &extruders_1based, const MixedSubLayerGroups &groups)
{
    if (groups.empty() || extruders_1based.size() < 2)
        return;

    const size_t n = extruders_1based.size();
    std::map<unsigned int, size_t> position;
    for (size_t i = 0; i < n; ++i)
        position.emplace(extruders_1based[i], i);
    if (position.size() != n)
        return; // duplicates: not expected after sort_remove_duplicates, leave the order alone

    // Edges between consecutive components of every group, both present on this layer.
    std::set<std::pair<size_t, size_t>> edges;
    std::vector<std::vector<size_t>>    successors(n);
    std::vector<size_t>                 in_degree(n, 0);
    for (const MixedSubLayerGroup &group : groups)
        for (size_t k = 0; k + 1 < group.components.size(); ++k) {
            const auto from = position.find(group.components[k] + 1);
            const auto to   = position.find(group.components[k + 1] + 1);
            if (from == position.end() || to == position.end())
                continue;
            if (edges.emplace(from->second, to->second).second) {
                successors[from->second].push_back(to->second);
                ++in_degree[to->second];
            }
        }
    if (edges.empty())
        return;

    // Kahn's algorithm; the ready extruder that is earliest in the current order goes first.
    std::priority_queue<size_t, std::vector<size_t>, std::greater<size_t>> ready;
    for (size_t i = 0; i < n; ++i)
        if (in_degree[i] == 0)
            ready.push(i);
    std::vector<unsigned int> sorted;
    sorted.reserve(n);
    while (!ready.empty()) {
        const size_t i = ready.top();
        ready.pop();
        sorted.push_back(extruders_1based[i]);
        for (size_t next : successors[i])
            if (--in_degree[next] == 0)
                ready.push(next);
    }
    // Components are ascending in every group, so the edges can not form a cycle.
    assert(sorted.size() == n);
    if (sorted.size() == n)
        extruders_1based = std::move(sorted);
}

namespace {

bool contains(const std::vector<unsigned int> &extruders_1based, unsigned int extruder_1based)
{
    return std::find(extruders_1based.begin(), extruders_1based.end(), extruder_1based) != extruders_1based.end();
}

// Is the extruder directly above (below) another component of a group, which prints at the same layer?
bool has_component_below(unsigned int extruder_1based, const std::vector<unsigned int> &extruders_1based, const MixedSubLayerGroups &groups)
{
    for (const MixedSubLayerGroup &group : groups)
        for (size_t k = 0; k + 1 < group.components.size(); ++k)
            if (group.components[k + 1] + 1 == extruder_1based && contains(extruders_1based, group.components[k] + 1))
                return true;
    return false;
}

bool has_component_above(unsigned int extruder_1based, const std::vector<unsigned int> &extruders_1based, const MixedSubLayerGroups &groups)
{
    for (const MixedSubLayerGroup &group : groups)
        for (size_t k = 0; k + 1 < group.components.size(); ++k)
            if (group.components[k] + 1 == extruder_1based && contains(extruders_1based, group.components[k + 1] + 1))
                return true;
    return false;
}

} // namespace

void end_with_next_layer_start(std::vector<unsigned int> &extruders_1based, const MixedSubLayerGroups &groups,
                               const std::vector<unsigned int> &next_extruders_1based, const MixedSubLayerGroups &next_groups,
                               bool keep_first)
{
    if (extruders_1based.size() < 2)
        return;
    auto can_start_next = [&](unsigned int extruder_1based) {
        return extruder_1based != 0 && contains(next_extruders_1based, extruder_1based) &&
            ! has_component_below(extruder_1based, next_extruders_1based, next_groups);
    };
    if (can_start_next(extruders_1based.back()))
        return;
    // The lowest numbered candidate, so the choice does not depend on the order the optimizer left.
    std::optional<size_t> best;
    for (size_t i = keep_first ? 1 : 0; i + 1 < extruders_1based.size(); ++i) {
        const unsigned int extruder_1based = extruders_1based[i];
        if (can_start_next(extruder_1based) && ! has_component_above(extruder_1based, extruders_1based, groups) &&
            (! best || extruder_1based < extruders_1based[*best]))
            best = i;
    }
    if (best)
        std::rotate(extruders_1based.begin() + *best, extruders_1based.begin() + *best + 1, extruders_1based.end());
}

} // namespace Slic3r::FullSpectrum

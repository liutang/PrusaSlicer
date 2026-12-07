#pragma once

// Mixed color sublayer (doc/specs/mixed-color-sublayer.md, sections 5.1, 5.3, 5.4).
// A blend virtual extruder on a layer is printed as one thin sublayer per component instead of
// alternating whole layers. This file holds the pure data and ordering logic; ToolOrdering wires it in.

#include <cstddef>
#include <optional>
#include <vector>

#include "VirtualExtruder.hpp"

namespace Slic3r::FullSpectrum {

struct MixedSubLayerGroup
{
    // The blend's virtual extruder id, 1-based like PrintRegion::source_virtual_extruder_id().
    unsigned int virtual_extruder_id = 0;
    // Nominal height of the layer being split.
    double layer_height = 0.;
    // Physical extruders, 0-based, ascending. The last one prints on top.
    std::vector<unsigned int> components;
    // Sublayer height of each component, same order as components. Sums to layer_height.
    std::vector<double> sub_heights;

    // Index of a 0-based physical extruder in components, or nullopt if it is not part of this group.
    std::optional<size_t> component_index(unsigned int extruder_id_0based) const;
    // Share of a full-layer extrusion that component i prints: sub_heights[i] / layer_height.
    double flow_ratio(size_t i) const;
    // Top Z of component i's sublayer, for a layer whose top is print_z.
    double sub_layer_top_z(double print_z, size_t i) const;
    // The component that prints last (on top), 0-based.
    unsigned int top_component() const { return components.back(); }
};

using MixedSubLayerGroups = std::vector<MixedSubLayerGroup>;

// Build the group for a blend on a layer of the given height. Components outside 1..num_physical_extruders
// or with a ratio <= 0 are dropped, repeated extruders are merged and ratios are normalized.
// Returns nullopt for a gradient, or when fewer than two components remain (nothing to split).
std::optional<MixedSubLayerGroup> make_mixed_sub_layer_group(
    const VirtualExtruder &virtual_extruder, double layer_height, unsigned int num_physical_extruders);

// The 1-based top component of a blend that sublayer mode splits, or 0 when the id is not such a blend
// (a physical extruder, a gradient, or a blend with fewer than two usable components).
// In sublayer mode a blend region uses this extruder as its config extruder (spec 5.2).
unsigned int sublayer_top_component(unsigned int virtual_extruder_id,
    const VirtualExtruders &virtual_extruders, unsigned int num_physical_extruders);

// Find the group of a virtual extruder for a layer height, or nullptr.
// Objects with different layer heights can share a print_z, so the height is part of the key.
const MixedSubLayerGroup *find_mixed_sub_layer_group(
    const MixedSubLayerGroups &groups, unsigned int virtual_extruder_id, double layer_height);

// The physical extruder (1-based) that prints support set to a virtual extruder (spec Q2), with the option on or off:
// the top component of a blend, the first stop of a gradient. Both print the object anyway, so they hold filament.
// 0 if the id is not a virtual extruder or has no valid physical extruder.
unsigned int support_extruder_for_virtual(unsigned int virtual_extruder_id,
    const VirtualExtruders &virtual_extruders, unsigned int num_physical_extruders);

// Find the group of a virtual extruder on any layer height, or nullptr. The components do not depend on the height.
const MixedSubLayerGroup *find_mixed_sub_layer_group(const MixedSubLayerGroups &groups, unsigned int virtual_extruder_id);

// Reorder extruders (1-based, as in ToolOrdering::reorder_extruders) so that inside every group the
// components print in ascending order. Among the extruders that are free to go next, the one earliest in
// the current order goes first, so the optimizer's choice is kept wherever the constraint allows.
// Extruders that are not components keep their relative order.
void enforce_mixed_component_order(std::vector<unsigned int> &extruders_1based, const MixedSubLayerGroups &groups);

// One layer lookahead, applied after enforce_mixed_component_order. If the layer does not end with an extruder the
// next layer can start with, move one that can to the end, so the next layer starts without a tool change. An
// extruder can start the next layer if it prints there and is not above another component of a group there. It can
// go last here if it is not below another component of a group here. The first extruder stays first if keep_first is
// set (it is the loaded one, or needed first for another reason). The relative order of the others is kept.
// Extruders are 1-based; a 0 ("don't care") in the next layer is ignored.
void end_with_next_layer_start(std::vector<unsigned int> &extruders_1based, const MixedSubLayerGroups &groups,
                               const std::vector<unsigned int> &next_extruders_1based, const MixedSubLayerGroups &next_groups,
                               bool keep_first);

} // namespace Slic3r::FullSpectrum

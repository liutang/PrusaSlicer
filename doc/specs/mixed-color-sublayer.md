# Spec: Mixed color sublayer

Status: IMPLEMENTED (steps 1-6 done, test print passed; not released yet)
Target: PrusaSlicer 2.9.7 Extended (this fork)
References: Bambu Studio `master` (origin of the feature), OrcaSlicer `main` (port by Ian Bassi, Aug 2026)

## 1. Summary

Add a process setting **Mixed color sublayer** (`mixed_color_sublayer`). When on, a layer that is printed with a
FullSpectrum virtual extruder (blend) is not assigned to one physical extruder. It is split into one thin
sublayer per component, each printed at a fractional Z with proportionally scaled flow:

```
blend 75% T0 + 25% T1, nominal layer Z 0.60 -> 0.80 (lh = 0.20)
  T0: z = 0.75, height 0.15, flow x 0.75
  toolchange
  T1: z = 0.80, height 0.05, flow x 0.25
```

Both sublayers share the same XY contour, so shallow slopes show no stripes and flat tops show the blended color.
When off, behavior is unchanged from today (one whole component per layer, cycle from `VirtualExtruder::build_sequence`).

Primary hardware: Bondtech INDX 8T (toolchanger, off-bed purge, wipe tower disabled). Other multi-tool printers are secondary.

## 2. Goals / non-goals

Goals (v1)
- G1. Blend-type virtual extruders (2..`MAX_BLEND_COMPONENTS` components) split into sublayers with correct Z, flow and height.
- G2. Perimeters, infill, ironing and supports of a blend region are generated once (whole), then emitted per component.
- G3. Tool order inside a layer honors component order (see 5.4) and minimizes toolchanges across regions.
- G4. Preview, G-code time estimate, filament usage per physical extruder, and cooling/pressure equalizer remain correct.
- G5. Off state is bit-identical to current output.
- G6. Project round-trip: setting stored in 3MF/config bundles, old projects load with it off.

Non-goals (v1, deferred)
- Gradient virtual extruders (Z-varying ratios, curves, per-part gradients). Bambu: ~400 of ~600 lines of `resolve_mixed_filaments`.
- Wipe tower support for sublayers (require wipe tower off when the setting is on and the printer is multi-extruder, warn).
- Adaptive layer height ("swallowed" layers). Later resolved: each layer is split by its own height, see Q4.
- Spiral vase combination, sequential printing (warn and ignore the setting).
- SLA, single-extruder multi-material (MMU) printers: setting hidden.

## 3. Reference behavior (what we copy, and where we differ)

Bambu/Orca algorithm (`ToolOrdering::resolve_mixed_filaments`, `GCode.cpp` sublayer block):

1. For each layer and each mixed slot on it (layer index > 0): `sub_h[k] = ratio[k] * lh`.
2. Components sorted by physical ID ascending, so the highest ID prints last (top surface). Gradient is the only exception.
3. Emit order per component k: `sub_z = print_z - lh + sum(sub_h[0..k-1]) + sub_h[k]`; `flow_scale = sub_h[k] / lh`; reported path height = `sub_h[k]`.
4. First layer is never split (bed adhesion).
5. Component order across the layer is enforced by a DAG topological sort (`enforce_mixed_component_order`) over the optimizer's extruder order.
6. Off path: deficit round-robin with ratios snapped to simple fractions.

Differences from reference
- D1. Virtual extruders here are FullSpectrum `VirtualExtruder` objects with `components[{extruder_id, ratio}]`, not "mixed filament slots" with string-encoded config. Reuse them; add no `filament_mixed_*` options.
- D2. Prusa 2.9 G-code path is `ExtrusionOrder::get_extrusions` -> `ExtruderExtrusions` -> `GCodeGenerator::extrude_slices`, not Orca's `ObjectByExtruder` loop. Orca's block is a design reference, not code to paste.
- D3. Ratio quantization: sublayer mode uses exact ratios (no snapping); off mode keeps current FullSpectrum quantization.

## 4. User-facing behavior

- Setting `mixed_color_sublayer` (bool, default false), Print Settings > Layers and perimeters (next to layer height), simple mode. Always shown, but enabled only when the project has at least one blend virtual extruder and the printer has more than one extruder (the Prusa Tab can disable a line, not hide it).
- Tooltip: "Split layers that use a mixed filament into thin sublayers, one per component, instead of alternating whole layers."
- Validation warnings (non-blocking): wipe tower enabled; sequential printing; any gradient virtual extruder used (it keeps today's per-layer behavior); a sublayer thinner than the component's `min_layer_height` (Q3, using the thinnest layer of the object, so adaptive and variable layer heights are covered, Q4); components of one blend with different nozzle diameters (5.2); a blend set as support or support interface extruder, which prints with the blend's top component (Q2, shown with the option on or off).
- Preview: the legend/color of a blend region is unchanged. Layer slider shows nominal layers only (no extra layers per sublayer).
- G-code: each sublayer pass is wrapped in `;MIXED_SUBLAYER virtual=<id> component=<extruder> z=<z> height=<h>` and `;MIXED_SUBLAYER_END` (debug aid and post-processing hook, also used by tests).

## 5. Design

### 5.1 Data

- Print config: add `mixed_color_sublayer` (`ConfigOptionBool`) to `PrintConfig` / print preset keys. No new filament-level keys.
- `LayerTools` gains `std::vector<MixedSubLayerGroup> mixed_sub_layer_groups` with: `virtual_extruder_id`, `layer_height`, `components` (0-based physical, sorted ascending), `sub_heights`.
- `PrintRegion::source_virtual_extruder_id()` already tags regions that came from a virtual extruder. It is the join key between regions and groups.

### 5.2 Slicing stage (Q1 resolved by spike, see section 11)

Today `remap_virtual_extruders_to_physical` (`PrintObjectSlice.cpp` ~625, painted segmentation) and
`remap_virtual_region_slices_to_physical` (~994, volume regions) move the blend area of each layer into the
`LayerRegion` of one physical extruder and merge it (`closing_ex`) with whatever that region already holds.

Decision: **Option A**. In sublayer mode, for layers with index > 0, do not run the remap for blend regions.
The blend area stays in its own `PrintRegion`, which already carries `source_virtual_extruder_id()` and whose
perimeter/infill extruders equal the virtual id (> `num_physical_extruders`). Perimeters and infill are then
generated once for the whole blend area. Layer 0 keeps the current remap.

Option B (send the blend area to one canonical physical region) is rejected: the blend area merges with the genuine
region of that physical extruder and the two can no longer be told apart (spike: 367 mm2 blend + 367 mm2 real = 734 mm2 in one region).

Consequence: `ToolOrdering` sees the blend region directly in `collect_extruders` and expands it (5.3). Without that
expansion the virtual id leaks into the G-code as a tool that does not exist (spike: `T8` on an 8-tool printer).

Decision (per-extruder lookups): **the blend region's config extruder is its top component.** In sublayer mode the
region's `perimeter_extruder`, `infill_extruder` and `solid_infill_extruder` are set to the blend's highest physical
component when the region is created; the blend identity lives only in `source_virtual_extruder_id()`. Every
per-extruder lookup (flow and nozzle diameter in `PrintRegion`/`LayerRegion`, `PerimeterGenerator`, `PrintObject`,
`SupportCommon`, ironing) then reads a real extruder, including lookups nobody audited and ones added by upstream merges.
Rules that follow:
- A region is a blend region when `source_virtual_extruder_id()` names a blend; it is never detected by comparing its
  config extruder with the virtual id (step 3's `collect_extruders` check changes accordingly).
- Which toolchange passes print a blend region is decided by the layer's `MixedSubLayerGroup`, not by the region's config
  extruder, so the lower components still print it.
- The top component's settings are exact when all components share a nozzle diameter. A blend whose components differ
  gets a validation warning (adapted from Bambu Studio, which rejects such a mix on the CLI).

Rejected: keep the virtual id and audit every lookup (about ten sites today, and each upstream merge can add one that
silently falls back to extruder 1 through `get_at()`). Bambu Studio keeps the mixed id in its regions, but there a mixed
filament is a real config slot, so every per-filament vector has an entry for it; this fork's per-extruder vectors hold
physical extruders only.

### 5.3 Tool ordering

In `ToolOrdering` after `collect_extruders`, add `resolve_blend_sublayers()`:
for every layer with index > 0 and every region with `source_virtual_extruder_id`, create the group, replace the
canonical extruder with all components in `layer_tools.extruders`, keep `sort_remove_duplicates` semantics.
Existing flush/toolchange optimization then runs on the expanded set.

### 5.4 Order constraint

Within a layer, component order must be `c0 -> c1 -> ...` (ascending ID) per group. Implement as a DAG topological
sort that prefers the optimizer's original position (port of `enforce_mixed_component_order`; ~80 lines, self-contained).
Conflicts between groups (a before b in one, b before a in another) are impossible with ascending-ID ordering.

One layer lookahead (`end_with_next_layer_start`, after the sort, Optimized tool change ordering only): the sort makes
each layer end with a top component, which usually can not start the next layer, so every layer started with a tool
change. If the last extruder can not start the next layer, the lowest numbered extruder that can (prints on the next
layer, not above another component of a group there) and may go last here (not below another component of a group
here) moves to the end. The first extruder stays first if it is the loaded one or has to start the layer (color change,
first layer with a wipe tower). Applies to layers that have groups or precede one that has. Hedgehog test (4 tools,
blends 2+4, 3+4, 2+3, 1+2+3): 985 -> 924 tool changes, the minimum over all valid orders of every layer (exhaustive
search), and about 13 min less. Layers alternate (e.g. 1,2,3,4 then 2,3,4,1), so "don't care" support alternates
colors like Bambu Studio. Orca/Bambu instead forecast before the order is constrained (`solve_extruder_order_with_forcast`,
all orders of this and the next layer for up to 5 filaments, minimizing flush volume), and `enforce_mixed_component_order`
then re-sorts, which can undo the forecast's choice of the last filament. With Cyclic ordering the fixed order is kept and
there is no lookahead.

### 5.5 G-code emission

In `process_layer`, for each `ExtruderExtrusions` whose extruder is a component of a group on this layer:

1. Set `m_sub_layer_flow_ratio = sub_h / lh`, `m_sub_layer_height = sub_h`, `m_sub_z = sub_z`.
2. Emit the group's region extrusions (perimeters, infill, ironing, plus support if the support extruder is the virtual one) with `get_extrusions` filtered to regions tagged with the virtual id.
3. Hook points:
   - `extrude_smooth_path`: `e_per_mm = e_per_mm3 * mm3_per_mm * m_sub_layer_flow_ratio`; `path_attr.height = m_sub_layer_height` for the `;HEIGHT:` tag.
   - Travel/first-point Z: replace `m_last_layer_z` (`GCode.cpp` ~3513, ~3757) with the active sublayer Z, using the existing `height_fraction` machinery.
   - Reset ratio/height/Z after the group; restore `m_last_layer_z` to the nominal `print_z` so the next layer's Z and `;LAYER_CHANGE` are unaffected.
4. Volumetric speed caps (`general_volumetric_cap`, `filament_volumetric_cap`) use the scaled `mm3_per_mm`, so sublayer speeds are not slowed.

### 5.6 Downstream consumers (must be checked)

- `GCodeProcessor`: layer detection by `;LAYER_CHANGE` / `;Z:` only; sublayer Z must not create layers. Per-extruder usage must use scaled E.
- `CoolingBuffer` / `PressureEqualizer`: per-layer time and per-extrusion width/height assumptions.
- Time estimator: toolchange count rises; confirm tool change time per toolchange is applied.
- Binary G-code (`.bgcode`) metadata: filament mm/cm3/g per extruder.

All four checked in step 5, none needed a code change (section 18).

## 6. Config and project compatibility

- `mixed_color_sublayer` stored in print presets and 3MF config; missing key means false.
- No change to the FullSpectrum 3MF virtual extruder serialization in v1.
- Presets shipped with the fork: leave default false. No profile edits.

## 7. Testing / acceptance criteria

Automated (Catch2 in `tests/`, plus a script reusing the checks of `prusa-sublayer-mix/test/verify_gcode.py`):

- AT1. Off: G-code for the existing blend test models is byte-identical to the current build.
- AT2. 75/25 blend, 0.20 layer, layer index 3: two passes; z = 0.60+0.15 and 0.60+0.20 (within 1e-4); E ratio between passes 3:1 (+-1%).
- AT3. Sum of sublayer heights equals nominal layer height; sum of E per layer equals the single-tool E of the same region.
- AT4. Layer 0 is unsplit.
- AT5. Tool order: lower ID before higher ID in every split layer; no extra toolchanges versus the minimum for single-region prints. With Optimized ordering, a layer that can end with an extruder the next layer starts with does so (lookahead, 5.4); the minimum is over the whole print, not each layer on its own.
- AT6. Z never decreases within a layer and the next layer's first Z is its own nominal range.
- AT7. 3 components sum to 100%; ratios 1/3 each produce equal heights.
- AT8. Wipe tower on + sublayer on emits the warning and still slices.
- AT9. Per-extruder filament usage in the G-code footer matches a sum over extrusions.
- AT10. 3MF round trip keeps the setting; an old 3MF loads with it off.

Manual: slice the `SublayerMix_5Band_Demo` project on the INDX 8T profile, inspect preview, print a test cube with a shallow slope in two colors.

## 8. Risks

- R1. Slice-stage change (5.2) touches region merging; perimeters/infill caches in `PrintApply` may invalidate wrongly. Mitigation: make the remap mode part of the region hash.
- R2. Toolchange explosion on 8-tool INDX (up to N components x layers). Mitigation: order passes across regions to minimize changes; document expected count.
- R3. Thin sublayers below extrusion limits (ratio x lh below ~0.04 mm at 0.4 nozzle) cause under-extrusion. Mitigation: clamp or warn (Q3).
- R4. Upstream merge friction: changes in `GCode.cpp` and `PrintObjectSlice.cpp` are in hot files. Keep new logic in `Feature/FullSpectrum/` and add thin hooks.
- R5. Licensing: Bambu/Orca code is AGPL-3.0, same as PrusaSlicer, so porting is permitted. Keep attribution in file headers.

## 9. Implementation plan (each step lands with its tests)

Branching: implementation branches start from `v2.9.7-extended` at or after `74bfc49c92` (PR #24, the gradient fix), so they include the bounds-checked ironing lookup and the gradient range fix.

1. (Done) Q1, Q7 and ToolOrdering/emission spikes, see sections 11 and 12.
2. Config option + Tab UI + validation warnings (no behavior).
3. `resolve_blend_sublayers()` + DAG ordering + `LayerTools` data, unit tested without G-code.
   Landed as `Feature/FullSpectrum/MixedSubLayer.{hpp,cpp}` (`MixedSubLayerGroup`, `make_mixed_sub_layer_group`,
   `enforce_mixed_component_order`) plus `LayerTools::mixed_sub_layer_groups`. The expansion is done inline in
   `ToolOrdering::collect_extruders` instead of a separate `resolve_blend_sublayers()` pass, and the ordering runs at the
   end of each layer in `reorder_extruders`. It is inert: the slice-stage remap still runs, so no region reaches
   `ToolOrdering` with a virtual id and the G-code is unchanged (checked on `sublayer-cases.3mf`).
4. (Done) G-code emission hooks (5.5), AT1-AT7. See section 17.
   Also lands here, because each change on its own would print blends wrongly: skipping the remap for layers > 0
   (5.2), keeping painted virtual ids as their own regions (Q7), and giving blend regions their top component as config
   extruder (decided, see 5.2).
5. (Done) Downstream checks (5.6), AT9, Q2, Q4. See section 18. Also: blend support and support interface extruders print with the top component and
   warn (Q2), tested with the option on and off. Variable layer height (Q4): a test with a layer height profile, and the
   thin sublayer warning checking the thinnest actual layer.
6. (Done) Docs: release notes draft in `mixed-color-sublayer-release-notes.md`, paste-ready for the GitHub release,
   which is where this fork documents its features. No README change: the README lists no features and links to the
   release notes. The option's tooltip already says what the notes say. Still to add before release: a photo for the
   notes (in `doc/images/mixed-color-sublayer/`, like the other features).

## 10. Open questions

- Q1. RESOLVED: Option A, see 5.2 and section 11.
- Q2. RESOLVED, implemented in step 5: a blend set as `support_material_extruder` or `support_material_interface_extruder` prints with the blend's top component, in both sublayer modes, with a non-blocking warning. Today `clamp_exturder_to_default` (`PrintObject::object_config_from_model_object`) silently replaces it with extruder 1 for both settings, with the feature on or off. Extruder 1 may hold no filament (PrusaSlicer assumes every configured extruder is loaded), which leaves overhangs unsupported; the top component is always loaded because the model uses it. Rejected: keep extruder 1 and warn (the failure stays possible and the warning is easy to miss); split supports into sublayers (independent support layer heights, extra tool changes for removed material, mixes soluble or breakaway interface material); refuse to slice (breaks existing projects); alternate components per layer when the option is off (extra tool changes, two rules). Model region extruders (`perimeter_extruder`, `infill_extruder`, `solid_infill_extruder`) already keep their virtual id and are not affected.
- Q3. RESOLVED: warn only, against the printer's per-extruder `min_layer_height` (section 4).
- Q4. RESOLVED: adaptive and variable layer height are supported. Each layer's groups are built from that layer's own height (`layer.height` in `ToolOrdering::collect_extruders`) and looked up by virtual id and height, so a thinner layer splits into proportionally thinner passes, and objects with different heights at the same print_z get separate groups. No equivalent of Bambu's "swallowed layer" mechanism (Orca main has none either). Step 5 added a test with a layer height profile and made the thin sublayer warning (section 4) check the thinnest layer above the first one (object `layer_height`, the layer height profile and height range overrides) instead of the nominal `layer_height` alone.
- Q5. RESOLVED: always highest ID on top, same as Bambu/Orca for blends (section 3, rule 2). Their dominant-on-top case applies only to gradients, which are not split here. Confirmed on a Bambu Studio export of the hedgehog test: all four mixed filaments (2+4, 2+3, 3+4, 1+2+3) print the highest ID last, including the 50/50 ones. The visible color therefore depends on extruder numbering: putting the dominant color on the highest extruder makes it show on shallow slopes.
- Q6. RESOLVED: no conflict found; GCodeProcessor ignores unknown comments. Tags: `;MIXED_SUBLAYER ...` and `;MIXED_SUBLAYER_END`.
- Q7. RESOLVED: painted blends work with Option A using three small changes, see section 11.

## 11. Spike results (Q1)

Setup: `doc/specs/spikes/q1-virtual-extruder-test.3mf` (the 5-band demo with one strip volume assigned to virtual extruder 9 = 75% E1 + 25% E2),
`doc/specs/spikes/q1-skip-remap.patch` (env gate `SPIKE_SKIP_REMAP=1` for the volume-region remap plus a per-layer region dump `SPIKE_DUMP=1`). CLI slice with the patched build.

Layer 2 regions (area in mm2, perimeter extruder, source virtual id):

| Mode | Regions |
|---|---|
| Current (remap) | E1 367, E7 367, E8 367, **E2 734 (blend merged into real E2 region)** |
| Skip remap | E1 367, **E9 367 (source_virtual 9)**, E7 367, E8 367, E2 367 |

Findings
- F1. The remap destroys the identity of the blend area by merging it into a physical region. Option B cannot work.
- F2. With the remap skipped the blend area is its own region and slicing completes without error.
- F3. The region keeps `perimeter_extruder = infill_extruder = 9`, so `ToolOrdering` can detect it with `is_virtual_extruder`.
- F4. Without a ToolOrdering expansion the G-code references `T8` (non-existent tool); GCodeProcessor logs "invalid toolchange".
- F5. Not tested: layer-0 handling, support interface, and the G-code side.
- Build note: `build/` was stale (full libslic3r rebuild, ~15 minutes on 12 cores); incremental rebuilds after that take seconds to a minute.

### Q7 spike: painted blends

Setup: `doc/specs/spikes/q7-virtual-extruder-painted-test.3mf` (two strips painted with MM segmentation: one with virtual extruder 9, one with real E2),
`doc/specs/spikes/q7-painted-skip-remap.patch` (cumulative on top of the Q1 gate; `SPIKE_SKIP_REMAP=1`).

Three changes were enough to keep painted blend areas as their own region:
1. `PrintApply.cpp` (~1644): keep virtual ids in `painting_extruders` next to the expanded physical ids (the physical ones are still needed for layer 0).
2. `PrintApply.cpp` (~1109): create the painted region for a virtual id with `source_virtual_extruder_id` set (`get_create_region(cfg, source_virtual)`).
3. `PrintObjectSlice.cpp`: skip `remap_virtual_extruders_to_physical` (~625) and size `by_extruder` in the MM split loop from the segmentation (`segmentation.front().size()`), not from `nozzle_diameter.size()`, so the virtual slots are visited.

Layer 2 areas (mm2):

| Region | Current (remap) | Option A |
|---|---|---|
| E6 | 342.2 | 327.1 |
| E2 | 432.1 | 407.2 |
| **E9 (virtual, own region)** | none | **40.0** |

The blend area (40.0) equals what left E6 (15.1) and E2 (24.9). Layer 1 shows the same. The virtual region carries `source_virtual 9`, extruder 9. Same `T8` leak as Q1 without ToolOrdering expansion.

Caveats: the loop in `PrintObjectSlice.cpp` assumes a PaintedRegion exists for every non-empty segmentation slot (only an `assert` guards it), so when sublayer mode is on every virtual slot that can appear must get a PaintedRegion (also for painted regions inside layer ranges and for modifiers). Layer 0 must still remap (needs the physical regions kept in change 1).

## 12. Spike results (ToolOrdering expansion and G-code emission)

Patch: `doc/specs/spikes/to-expansion-full.patch` (cumulative: Q1 and Q7 gates plus the changes below; enabled with `SPIKE_SKIP_REMAP=1 SPIKE_SUBLAYER=1`).
Run on both test projects.

Hooks that worked (all small):
1. `LayerTools` gets `spike_groups` (virtual id, ascending physical components, `sub_h`, layer height). Filled in `ToolOrdering::collect_extruders` when a region has `source_virtual_extruder_id()` equal to the extruder it asks for. The components are pushed into `layer_tools.extruders` instead of the virtual id (3 call sites: perimeter, solid infill, infill).
2. `ExtrusionOrder.cpp`, normal-extrusion `should_pick_extrusion`: a blend region is picked by every component's pass (membership instead of equality).
3. `GCodeGenerator::extrude_slices`: per island, look up the group by `island.region->source_virtual_extruder_id()` and the current extruder, then set `m_last_layer_z = nominal - lh + cumulative + sub_h`, a flow ratio `sub_h / lh` and a height; restore after the island. Other regions in the same extruder pass keep their normal Z and flow.
4. `GCodeGenerator::_extrude`: copy `path_attr`, scale `mm3_per_mm` by the ratio and set `height` (so the `;HEIGHT:` tag is right).

Observed (volume test, 0.20 layer, 75/25, layer at Z 0.6):
- Order and Z: T0 pass at z 0.55, `;HEIGHT:0.15`; toolchange; T1 pass at z 0.60, `;HEIGHT:0.05`. Regions of other extruders in the same pass print at 0.60 with `;HEIGHT:0.2`.
- Flow: 182 identical XY extrusion moves per pass; E sum 23.108 vs 7.703, ratio 3.000 (exact).
- Geometry is shared: no duplicate walls, because the region was sliced once (Q1/Q7).
- Virtual id never reaches the G-code (no `T8`, no GCodeProcessor errors). Both the volume and painted projects slice cleanly.
- Off state: G-code identical to the unpatched build apart from 4 timestamp/estimate lines (G5 holds for the spike).
- Filament usage footer stays consistent (total 5.52 g with and without the feature; E1/E2 shift as expected).

Not verified (still open):
- (Resolved in section 13) Pass order enforcement.
- Layer 0 was split too (the spike gated the remap for all layers); the design says layer 0 keeps the old remap.
- Ironing, support, skirt/brim with a virtual extruder, `extruder_override` (color change), wipe tower, sequential printing, spiral vase, cooling buffer behavior, time estimate with the extra toolchanges, `.bgcode`.
- Z travel behavior between sublayers was only inspected in text; no print test.

## 13. Spike results (component pass ordering)

Patch: `doc/specs/spikes/ordering-full.patch` (cumulative, includes sections 11 and 12). Test: `doc/specs/spikes/ordering-flip-test.3mf`
(only E1, E2 and a 75/25 blend; E1 and E2 are the only extruders, so `reorder_extruders` rotates the previous layer's last extruder to the front).

Reproduction (before): 5 of 10 blend layers printed E2 first, then E1, so Z dropped inside the layer (for example 0.80 then 0.75) and the visible top component was E1.
Cause: `ToolOrdering::reorder_extruders` moves the previous layer's last extruder to the front, which can put a higher component before a lower one.

Fix that worked: inside the loop of `reorder_extruders`, right before `last_extruder_id = lt.extruders.back()` (extruders are 1-based there), run a Kahn topological sort
over edges `c0 -> c1 -> ...` of every group on the layer, using the optimizer's position as the tie-break priority. If the sort does not cover all extruders, keep the optimizer's order.
Doing it inside the loop matters: the next layer's start extruder then comes from the corrected order. ~30 lines, no new state.

Results (after): 0 flips on all three test projects (flip test 20 passes, volume test 20, painted test 50). XY extrusion total identical before/after (1442.9 mm).
Because every group's edges follow ascending ids, the constraint graph is always acyclic, so the fallback is never needed for blends alone.

Cost (inherent): a layer that starts on the higher component pays an extra toolchange. Flip test: toolchange macros 13 -> 22. Per flipped layer the tools go from `T0` to `T0, T1`.
The order inside a blend is fixed by the top-surface rule, so the cost cannot be removed by flipping the blend. The only lever is where the other extruders sit around the blend passes. Accept it in v1 and measure on real prints.

Footer note: the per-extruder `filament used` numbers moved with the extra toolchanges (+52 mm E1, +58 mm E2 in the flip test) while the XY extrusion total stayed equal, so the difference is toolchange prime/retract accounting, not material. Confirmed in step 5 (section 18): the footer counts net E, so it moves with retract and prime accounting around toolchanges.

## 14. Coverage matrix for the spikes

Test projects (generated, `doc/specs/spikes/make_sublayer_cases.py`, printer config taken from the 5-band demo):
`sublayer-cases.3mf` has six objects: `L0_blend` (blend from layer 0), `Iron_blend` and `Iron_ctrl` (same box, blend vs E1),
`Overhang_blend` and `Overhang_ctrl` (T shapes that need support, blend vs E1), `E2_neighbor` (keeps E2 busy).
`sublayer-cases-colorchange.3mf` adds an M600 color change for E2 at Z 1.2.
Analysis: `doc/specs/spikes/analyze_sublayer_gcode.py`. Spike binary = cumulative patch from section 13, `SPIKE_SKIP_REMAP=1 SPIKE_SUBLAYER=1`; controls run with the feature off.

| Case | Result | Action |
|---|---|---|
| Layer 0 | **Fixed in spike (section 15):** first layer prints with one tool at full height (T0, 0.2) for all three blend objects; 0 sublayer passes on layer 0 | Carry into implementation. |
| Ironing | **Fixed in spike (sections 15, 16):** blend objects are ironed once, by the top component (T1), at nominal Z, with the same 309 lines as the control | None. |
| Supports, auto, extruder "current" | Pass: support total unchanged (130.5 mm with and without the feature), not duplicated, heights not scaled; it is spread differently over T0/T1 | None. |
| Supports, extruder set to the virtual id | Pass (no leak): Prusa already falls back to E1 for a virtual support extruder, with and without the feature | Q2 resolved: print with the top component and warn (step 5). |
| Wipe tower | Slices; both tools print the tower; 0 Z flips | Geometry not inspected. Spec keeps "off in v1, warn". |
| Sequential, 6 objects | Pass: 130 sublayer passes, 0 flips | None. |
| Color change (M600, E2, Z 1.2, blend layer) | Pass: one M600 at Z 1.2 on T1, 0 flips | None. |
| Per-layer tool change (`extruder_override`) | **Not reachable**: Prusa applies it only when the whole plate uses one extruder (MultiAsSingle), which a blend never is | Drop from scope. |
| Spiral vase | **Not reachable**: rejected for multi-material objects | Drop from scope. |
| Skirt / brim | Pass (earlier run): printed, no virtual id involved | None. |
| `.bgcode` | Pass: decoded with the `prusa-sublayer-mix` codec; same 130 passes and identical XY extrusion total (1602.61 mm) as ASCII | None. |
| Cooling buffer, time estimate, preview | **Pass (step 5, section 18)**: cooling slows both passes and keeps them in place; every toolchange is counted and timed; preview checked by eye on the hedgehog | None. |
| Physical print | **Pass (step 5, section 18)**: hedgehog on the Core One INDX | None. |

## 15. Spike results (layer 0 and ironing fixes)

Patch: `doc/specs/spikes/fix-l0-ironing-full.patch` (cumulative; replaces the earlier patches as the reference).

Changes:
1. Layer 0: both remap functions in `Feature/FullSpectrum/VirtualExtruder.cpp` (`remap_virtual_region_slices_to_physical`, `remap_virtual_extruders_to_physical`) run as before but skip layers above 0 in sublayer mode. The `PrintObjectSlice.cpp` gates from Q1/Q7 are removed; the remap always runs. On layer 0 the blend area moves into the physical region of the cycle's first extruder, so ToolOrdering sees no group there.
2. Ironing: in `GCodeGenerator::extrude_slices`, ironing ranges whose region belongs to a group are kept only when the current extruder is the group's last (top) component. Flow and Z are not touched, so ironing runs at nominal Z with normal ironing flow.

Results (all generated and earlier test projects, feature on, same binary):
- Layer 0: 0 sublayer passes on the first layer in every project. `L0_blend`, `Iron_blend`, `Overhang_blend` print layer 0 with T0 at height 0.2.
- Ironing: `Iron_blend`, `L0_blend`, `Overhang_blend` ironed once, by T1. Control `Iron_ctrl` unchanged (T0, 309 moves).
- No regressions: 0 Z flips and no `T8` in all 9 runs (base, ironing, supports, wipe tower, sequential, color change, volume, painted, ordering projects). Sublayer passes 130 -> 124 on the generated project (the 6 removed are the layer-0 passes).
- Off state: same 2-line timestamp difference to the unpatched build as before.

Open items from this section were explained in section 16 (out-of-bounds read in `Fill.cpp`), not by a stale build.

## 16. Ironing coverage gap: root cause (out-of-bounds read)

Symptom: in sublayer mode a blend box ironed 287 lines with `;WIDTH:1.50043`, the identical E1 box 309 lines with `;WIDTH:0.40161`; the blend ironing area was inset ~0.5 mm more on every side.

Cause: `Layer::make_ironing` (`Fill/Fill.cpp:882`) reads `print.config().nozzle_diameter.values[ironing_params.extruder - 1]`.
For a blend region the extruder is the virtual id (9) on an 8-extruder printer, so this reads past the end of the vector: undefined behavior.
It is the only unchecked `values[extruder - 1]` lookup in libslic3r; the other per-extruder lookups use `get_at()`, which falls back to extruder 1's value.

Confirmation: with `get_at()` instead of `values[]` (patch `doc/specs/spikes/fix-ironing-width-full.patch`), the blend box irons 309 lines at width 0.40161 with the same extents as the control, in 3 of 3 runs.
The undefined behavior also explains the earlier run where blend objects were not ironed at all.

**Pre-existing bug in the current release (feature off):** a gradient virtual extruder with explicit `minz`/`maxz` shorter than the object leaves its slices in the virtual region outside the range (the resolver returns 0 there and the remap skips those layers).
Clean build of `v2.9.7-extended` (no spike code), `doc/specs/spikes/gradient-short-range.3mf` with ironing, 3 runs:
- Every run emits 19 toolchanges to `T8`, a tool that does not exist; GCodeProcessor logs "invalid toolchange" 19 times.
- Ironing is non-deterministic: run 1 ironed the out-of-range region at width 1.50043, runs 2 and 3 did not iron it at all.
This is independent of the sublayer feature. **Fixed in the release** by [liutang/PrusaSlicer#24](https://github.com/liutang/PrusaSlicer/pull/24) (commit `74bfc49c92`): out-of-range gradient layers hold the first/last stop's extruder, and `make_ironing` uses `get_at()`. Because of that, the `Fill.cpp` hunk of `fix-ironing-width-full.patch` no longer applies (it is already in the base); the other spike patches apply cleanly on top of the fix.

Implementation rule for the sublayer feature: a blend region must not hand its virtual id to per-extruder config lookups. Options: give the region the top component as its config extruder and keep the identity only in `source_virtual_extruder_id()`, or audit every lookup. Decided: top component, see 5.2.

## 17. Step 4 results (emission)

What landed (behind `mixed_color_sublayer`; with the option off the G-code of the test projects is identical apart from the timestamp line):
- Slicing (5.2): both remaps skip split blends on layers above the first (`keep_sublayer_blends`). Gradients and blends that can not be split (fewer than two usable components) keep the old remap.
- Regions (5.2 decision): `region_config_from_model_volume` gives a split blend's roles its top component and keeps the blend in `source_virtual_extruder_id()`. A modifier inherits its parent's blend unless it sets `extruder`/`perimeter_extruder`. Painted split blends get their own painted region (Q7) with the same rule. Changing the option rebuilds the regions (like a virtual extruder change).
- Tool ordering (5.3): a blend region is found by its source blend and its role extruder being the top component. Wipe into infill/object is disabled for blend regions.
- Extrusion order: a blend region's walls and infill are picked by every component's pass. Ironing is picked normally, so it prints once, with the top component, at nominal Z and full flow.
- Emission (5.5): `begin_mixed_sub_layer_pass` / `end_mixed_sub_layer_pass` around each blend island's perimeters and each blend infill range: layer Z moved to the sublayer top, `mm3_per_mm` and height scaled in `_extrude` for the roles that belong to the blend.
- Warnings: mixed nozzle diameters in a blend; sublayer below `min_layer_height`.

Found while implementing (not in the spikes):
- With the top component as config extruder, a blend region's config equals a plain region of that extruder. `Layer::make_perimeters` and `make_fills` merge regions by config, so a painted blend vanished into the extruder-2 region (no walls or infill of its own). Fix: both groupings also compare `source_virtual_extruder_id()` (no effect with the option off: blend regions are empty there after the remap).
- A pass that starts where the nozzle already is gets no travel, and only travels write Z, so the first split layer printed its low pass at the nominal Z. Fix: the first extrusion of a pass, and the first after it, moves to the expected Z when the nozzle is elsewhere.

Verified (test projects, CLI):
- Volume (`q1`, `ordering-flip-test`, `sublayer-cases`) and painted (`q7`) blends split on every layer but the first; 0 order flips; flow ratio between the passes exactly 3.000 for 75/25 over identical move counts.
- Ironing on a blend: once, in the top component's pass. Wipe tower and sequential printing slice without errors and without order flips.
- Unit tests `[MixedColorSublayer]`: AT1 (off), AT2, AT3 (heights and total E vs whole-layer print within 1%), AT4, AT5 (order, at most two toolchanges per layer), AT6 (extrusion Z never drops, stays inside the layer), AT7, top component regions with and without a modifier, warnings.

Known limits (v1):
- A blend region whose infill uses a physical extruder that is also one of the blend's components prints that infill at the sublayer Z in that pass (flow is right; Z is up to one sublayer low).
- Cooling buffer, time estimate, preview, `.bgcode` metadata, the filament footer and a physical print were checked in step 5, section 18.

## 18. Step 5 results (downstream checks, Q2, Q4)

Code changes:
- Q2: `support_material_extruder` and `support_material_interface_extruder` set to a virtual extruder print with `FullSpectrum::support_extruder_for_virtual` (the top component of a blend, the first stop of a gradient), in both sublayer modes, instead of extruder 1. `Print::validate` warns once per setting and mixed filament.
- Q4: the thin sublayer warning uses the thinnest layer above the first one: the object's `layer_height`, the layer height profile and `layer_height` overrides in height ranges.

Downstream checks (5.6), all without code changes:
- Filament footer (AT9): with a plain toolchange, the footer per extruder equals the sum of the extruding moves per tool (within 0.1 mm), with the wipe tower on and off, and the total equals the same cube with the option off (within 2%). On the INDX hedgehog the footer is about 4.5% below the extruding moves, with the option on and off alike: `GCodeProcessor` counts net E per extruder, so retracts longer than their restarts around toolchanges (the INDX macro, `extra_loading_move`) are subtracted. That is stock accounting for any multi-tool print; the sublayer passes only add toolchanges.
- Cooling buffer: with slowdown forced on every layer, both components' passes slow down, and the passes, their Z and their order are unchanged.
- Pressure equalizer: passes and their Z unchanged; footer filament within 0.5% of the same print without it.
- Time estimate: `; total toolchanges` equals the T commands on the layers, and each costs `filament_unload_time` + `filament_load_time` in the estimate (`GCodeProcessor` adds them per T, so the extra sublayer toolchanges are included).
- `.bgcode`: the hedgehog sliced with the option on, as text and as binary: same toolchanges (924), filament per extruder within 0.4 mm and time within 2 s (E rounding in the binary encoding).
- Preview: layers and passes as expected on the hedgehog (checked by eye in the GUI).

Tests added (`[MixedColorSublayer]`): Q2 support with the option on and off for both settings; Q4 layer height profile (0.2 mm below 10 mm, 0.1 mm above: each pass is half its own layer, the warning fires only with the profile); AT9; cooling and pressure equalizer; toolchange count and time.

Physical print: `ColorMixingTestHedgehog` on a Core One INDX (4 x PLA, 0.4 mm nozzle, 0.15 mm layers, organic supports, Optimized ordering, 924 toolchanges). Printed without failures in 7 h 26 min against an estimate of 7 h 34 min. The blends show as mixed colors rather than visible stripes, every spike prints cleanly, and the organic supports (including the small branch starts without anything below them, see below) printed and came off. Minor: a few small specks of another filament on some spike tips, from oozing around toolchanges.

Organic supports in this project have about a dozen small branch starts (3-13 mm2, below Z 3.2 mm) with nothing below them. The same happens with the option off (11 vs 12), so it is PrusaSlicer's organic support generator, not this feature.

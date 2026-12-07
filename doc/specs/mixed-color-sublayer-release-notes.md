# Release notes draft: Mixed color sublayer

Paste-ready sections for the GitHub release that ships `feature/mixed-color-sublayer`. The images use relative links
so this file previews in the repository. In the release, link them like the earlier releases:
`https://github.com/liutang/PrusaSlicer/blob/<commit>/doc/images/mixed-color-sublayer/<file>?raw=true`.

---

## What is new

### Mixed color sublayer

Mixed filaments blend two or more of your filaments into a new color, for example magenta and yellow into red. Until
now they did that by switching color from layer to layer, which can show as stripes, most of all on gently sloped and
flat surfaces. Turn on **Mixed color sublayer** and every layer is printed in all the colors of the mix, as thin
sublayers on top of each other, for a smoother and more even blend. It works like the option of the same name in
Bambu Studio and OrcaSlicer.

<img src="../images/mixed-color-sublayer/sublayer-off-on.png" alt="Off: a stack of whole layers, alternating magenta and yellow. On: every layer split into a thin magenta and a thin yellow sublayer" width="600">

<img src="../images/mixed-color-sublayer/hedgehog-front.jpg" alt="Front of a printed hedgehog on the print bed, still on its tree supports, with spikes in pink, red, orange, yellow and green" width="266"> <img src="../images/mixed-color-sublayer/hedgehog-side.jpg" alt="Side of the hedgehog: a white face, pink spikes on the head, then orange, yellow and green spikes" width="266"> <img src="../images/mixed-color-sublayer/hedgehog-back.jpg" alt="Back of the hedgehog: rows of spikes in red, orange, yellow, green, blue and purple" width="266">

*Printed on a Bondtech INDX with four filaments: white, magenta, yellow and cyan. The red, orange, green and purple spikes are mixed filaments.*

You find the option in Print Settings, Layers and perimeters, below the layer height. It is available when the
project uses a mixed filament and the printer has more than one extruder.

* Each color gets a share of the layer that matches its share in the mix.
* The color of the highest-numbered extruder in a mix prints on top, so it shows most on flat and gently sloped
  surfaces. Put the color you want to stand out on the higher extruder.
* The first layer is printed in one color, for good bed adhesion.
* Variable layer height works.
* Gradients are not affected.

Printing takes longer, because every color of a mix needs its own tool change on every layer. To keep the number of
tool changes down, use **Optimized** toolchange ordering (Print Settings, Multiple Extruders). The hedgehog above took about
7 1/2 hours.

PrusaSlicer warns when the wipe tower is on (it purges at every tool change, so it uses much more filament), and
when a mix would need layers thinner than an extruder can print.

## Known limitations

* With the wipe tower on, expect much more purge material and a longer print.
* Mixed color sublayer together with printing objects one by one (Complete individual objects) has not been tested on
  a printer. Check the preview before printing.

## Compatibility

* The setting is saved in print profiles and projects. Older projects open with it off.
* Older versions of PrusaSlicer ignore the setting.

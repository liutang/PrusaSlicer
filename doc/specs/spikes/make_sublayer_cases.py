import json, os, shutil, sys, zipfile
src, out_dir = sys.argv[1], sys.argv[2]   # src = unpacked example dir (for printer config)

def box(x0, y0, z0, x1, y1, z1):
    v = [(x0,y0,z0),(x1,y0,z0),(x1,y1,z0),(x0,y1,z0),(x0,y0,z1),(x1,y0,z1),(x1,y1,z1),(x0,y1,z1)]
    t = [(0,2,1),(0,3,2),(4,5,6),(4,6,7),(0,1,5),(0,5,4),(1,2,6),(1,6,5),(2,3,7),(2,7,6),(3,0,4),(3,4,7)]
    return v, t

def merge(*parts):
    V, T = [], []
    for v, t in parts:
        o = len(V); V += v; T += [(a+o, b+o, c+o) for a, b, c in t]
    return V, T

def tee(x, y, ext_h=6.0):
    # stem 6x6 x ext_h, cap 22x6 x 2 on top -> overhangs on both sides need support
    stem = box(x+8, y, 0, x+14, y+6, ext_h)
    cap  = box(x, y, ext_h, x+22, y+6, ext_h+2)
    return merge(stem, cap)

# name, mesh, extruder
objects = [
    ("L0_blend",       box(30, 30, 0, 46, 46, 3),  9),   # blend from layer 0
    ("Iron_blend",     box(60, 30, 0, 76, 46, 2),  9),   # ironing: blend
    ("Iron_ctrl",      box(90, 30, 0, 106, 46, 2), 1),   # ironing: control, same shape
    ("Overhang_blend", tee(30, 70),                9),   # supports under a blend region
    ("Overhang_ctrl",  tee(70, 70),                1),   # supports control
    ("E2_neighbor",    box(110, 70, 0, 126, 86, 8), 2),  # keeps E2 busy, provokes order flips
]

def write(path, color_change=None):
    tmp = path + ".d"; shutil.rmtree(tmp, ignore_errors=True)
    os.makedirs(tmp + "/3D"); os.makedirs(tmp + "/_rels"); os.makedirs(tmp + "/Metadata")
    shutil.copy(src + "/[Content_Types].xml", tmp)
    shutil.copy(src + "/_rels/.rels", tmp + "/_rels/.rels")
    shutil.copy(src + "/Metadata/Slic3r_PE.config", tmp + "/Metadata/Slic3r_PE.config")
    xs = ['<?xml version="1.0" encoding="UTF-8"?>',
          '<model unit="millimeter" xml:lang="en-US" xmlns="http://schemas.microsoft.com/3dmanufacturing/core/2015/02" xmlns:slic3rpe="http://schemas.slic3r.org/3mf/2017/06">',
          ' <metadata name="slic3rpe:Version3mf">1</metadata>', ' <resources>']
    cfg = ['<?xml version="1.0" encoding="UTF-8"?>', '<config>']
    for i, (name, (V, T), ext) in enumerate(objects, 1):
        xs.append(f'  <object id="{i}" type="model"><mesh><vertices>')
        xs += [f'   <vertex x="{x}" y="{y}" z="{z}"/>' for x, y, z in V]
        xs.append('  </vertices><triangles>')
        xs += [f'   <triangle v1="{a}" v2="{b}" v3="{c}"/>' for a, b, c in T]
        xs.append('  </triangles></mesh></object>')
        cfg += [f' <object id="{i}" instances_count="1">',
                f'  <metadata type="object" key="name" value="{name}"/>',
                f'  <volume firstid="0" lastid="{len(T)-1}">',
                f'   <metadata type="volume" key="name" value="{name}"/>',
                '   <metadata type="volume" key="volume_type" value="ModelPart"/>',
                f'   <metadata type="volume" key="extruder" value="{ext}"/>',
                '   <metadata type="volume" key="matrix" value="1 0 0 0 0 1 0 0 0 0 1 0 0 0 0 1"/>',
                '  </volume>', ' </object>']
    xs.append(' </resources>'); xs.append(' <build>')
    xs += [f'  <item objectid="{i}" printable="1"/>' for i in range(1, len(objects) + 1)]
    xs += [' </build>', '</model>']; cfg.append('</config>')
    open(tmp + "/3D/3dmodel.model", "w").write("\n".join(xs))
    open(tmp + "/Metadata/Slic3r_PE_model.config", "w").write("\n".join(cfg))
    fs = json.load(open(src + "/Metadata/Prusa_Slicer_full_spectrum.json"))
    fs["virtual_extruders"] = [{"id": 9, "color": "#80C0A0",
                                "components": [{"extruder": 1, "ratio": 0.75}, {"extruder": 2, "ratio": 0.25}]}]
    json.dump(fs, open(tmp + "/Metadata/Prusa_Slicer_full_spectrum.json", "w"), indent=1)
    if color_change is not None:
        open(tmp + "/Metadata/Prusa_Slicer_custom_gcode_per_print_z.xml", "w").write(
            '<?xml version="1.0" encoding="utf-8"?>\n<custom_gcodes_per_print_z bed_idx="0">\n'
            f' <code print_z="{color_change}" type="0" extruder="2" color="#FF0000" extra="" gcode="M600"/>\n'
            ' <mode value="MultiExtruder"/>\n</custom_gcodes_per_print_z>\n')
    if os.path.exists(path): os.remove(path)
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as z:
        for root, _, files in os.walk(tmp):
            for f in files:
                full = os.path.join(root, f); z.write(full, os.path.relpath(full, tmp))
    shutil.rmtree(tmp)

write(os.path.join(out_dir, "sublayer-cases.3mf"))
write(os.path.join(out_dir, "sublayer-cases-colorchange.3mf"), color_change=1.2)
print("ok")

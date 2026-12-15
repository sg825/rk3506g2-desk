"""Build a reviewable KiCad project from the public CSV and JSON design data."""

import argparse
from collections import Counter, defaultdict
import csv
import json
import math
from pathlib import Path
import re
import subprocess
import tempfile
from uuid import NAMESPACE_URL, uuid5
from xml.etree import ElementTree

DATA = Path(__file__).resolve().parent / "data"
PROJECT = "RK3506G2"
BOARD = json.loads((DATA / "board.json").read_text(encoding="utf8"))
LAYER = [name for name, _ in BOARD["stackup_mm"] if name != "dielectric"]


def rows(table):
    with (DATA / (table + ".csv")).open(encoding="utf8", newline="") as file:
        return list(csv.DictReader(file))


def check(ok, message):
    if not ok:
        raise ValueError(message)


def grouped(table):
    groups = defaultdict(list)
    for row in rows(table):
        groups[row["ref"]].append(row)
    return groups


PARTS = {}
PLACED = {r["ref"]: r for r in rows("placement")}
PINS = grouped("pins")
LANDS = grouped("lands")
HOLES = grouped("holes")
TRACKS = rows("tracks")
VIAS = rows("vias")
LINKS = {(ref, p["number"]): p["net"] for ref in PINS for p in PINS[ref]}
NETS = {net: i for i, net in enumerate(sorted(set(LINKS.values())))}


def short_name(pin):
    name = pin["function"]
    if len(name) > 20:
        return next((s for s in name.split("/") if "GPIO" in s), name.split("/")[0])
    return name


def pcb_net(ref, number):
    if LINKS[ref, number]:
        return LINKS[ref, number]
    pin = next(p for p in PINS[ref] if p["number"] == number)
    name = short_name(pin).replace("/", "{slash}")
    field = "-" + name if name != number else ""
    return f"unconnected-({ref}{field}-Pad{number})"


PCB_NETS = dict(NETS)
for pin_key, net in LINKS.items():
    if not net:
        PCB_NETS[pcb_net(*pin_key)] = len(PCB_NETS)


def validate():
    for item in rows("bom"):
        refs = item["refs"].split()
        check(len(refs) == int(item["count"]), item["mpn"])
        for ref in refs:
            check(ref not in PARTS, "Duplicate " + ref)
            PARTS[ref] = item
    check(PARTS.keys() == PLACED.keys() == PINS.keys() == LANDS.keys(), "Reference mismatch")
    check(len(PLACED) == len(rows("placement")), "Duplicate placement")
    check(len(LINKS) == len(rows("pins")), "Duplicate logical pin")
    check(NETS[""] == 0, "Missing unconnected net")
    for ref, pins in PINS.items():
        pads = Counter(p["number"] for p in LANDS[ref])
        check(pads == Counter({p["number"]: int(p["lands"]) for p in pins}), ref)
        for pin in pins:
            check(not pin["net"] or pads[pin["number"]] > 0, ref + "." + pin["number"])
        check(PLACED[ref]["layer"] in ("F.Cu", "B.Cu"), ref)
        check(1 <= int(PLACED[ref]["sheet"]) <= len(BOARD["sheets"]), ref)
    for obj in TRACKS + VIAS + BOARD["areas"]:
        check(obj["net"] in NETS, obj["net"])
        if "layer" in obj:
            check(obj["layer"] in LAYER or obj.get("kind") == "region", obj["layer"])
    for pair in BOARD["pairs"]:
        check(set(pair.values()) <= NETS.keys(), str(pair))
    print(f"{len(PARTS)} parts, {len(LINKS)} pins, {len(NETS)-1} named nets, "
          f"{len(TRACKS)} tracks, {len(VIAS)} vias")
    print("Pins without a land:", " ".join(p["ref"] + "." + p["number"]
          for p in rows("pins") if p["lands"] == "0"))


def uid(key):
    # All linkage keys are derived from this new design, never from the source editor.
    return str(uuid5(NAMESPACE_URL, "urn:rk3506g2:desk:" + key))


def num(v):
    return f"{float(v):.6f}".rstrip("0").rstrip(".") or "0"


def xy(x, y):
    return num(x) + " " + num(y)


def board_xy(x, y):
    return xy(110 + float(x), 75 + float(y))


def footprint_id(ref):
    return "Desk:Pads_" + ref


def value(ref):
    part = PARTS[ref]
    return part["value"] if part["value"] and ref[0] in "RCLY" else part["mpn"]


def write(path, content):
    with path.open("w", encoding="utf8", newline="\n") as f:
        f.write(content + "\n")


def custom_pad(shape, x, y):
    # Independently constructed approximations for the two nonstandard packages.
    sx, sy = math.copysign(1, x), math.copysign(1, y)
    if shape == "CORNER":
        pts = [(sx*a, sy*b) for a, b in
               [(-.30,-.30),(.30,-.30),(.30,0),(-.05,0),(-.05,.30),(-.30,.30)]]
        anchor = (-.13*sx, -.13*sy)
    elif shape == "HALF_RING":
        pts = [(sx*(radius*math.cos(i*math.pi/36)-.66), radius*math.sin(i*math.pi/36))
               for radius, steps in ((.81, range(-18,19)), (.515, range(18,-19,-1)))
               for i in steps]
        anchor = (0, 0)
    else:
        raise ValueError(shape)
    poly = " ".join(f"(xy {xy(a-anchor[0], b-anchor[1])})" for a,b in pts)
    prim = f"(primitives (gr_poly (pts {poly}) (width 0) (fill yes)))"
    return x + anchor[0], y + anchor[1], prim


def footprint(ref, library=False):
    c = PLACED[ref]
    side = "F" if library else c["layer"][0]
    angle = 0 if library else c["angle_deg"]
    flip = -1 if side == "B" else 1
    pos = board_xy(c["x_mm"], c["y_mm"])
    sheet = uid("sheet" + c["sheet"])
    flags = " dnp exclude_from_bom" if PARTS[ref]["assembly"] == "DNP" else ""
    attr = "through_hole" if ref == "J1001" else "smd"
    mirror = "(justify mirror)" if side == "B" else ""
    result = [f'(footprint "{footprint_id(ref)}" (layer "{side}.Cu") '
              f'(uuid "{uid("fp"+ref)}") (at {pos} {angle})',
              f' (path "/{sheet}/{uid(ref)}") (attr {attr}{flags})']
    if library:
        result = [f'(footprint "Pads_{ref}" (version 20240108) (generator "desk") '
                  f'(layer "F.Cu") (attr {attr})']
    for key, text, dy in [("Reference", "REF**" if library else ref, 0), ("Value", value(ref), 1),
                         ("MPN", PARTS[ref]["mpn"], 2), ("LCSC", PARTS[ref]["lcsc"], 3)]:
        hide = "" if dy == 0 else " (hide yes)"
        result.append(f' (property "{key}" "{text}" (at 0 {dy} 0) (layer "{side}.Fab")'
                      f'{hide} (effects (font (size 0.45 0.45) (thickness 0.08)) {mirror}))')
    for i, row in enumerate(LANDS[ref]):
        pin = row["number"]
        net = pcb_net(ref, pin)
        link = f'(net {PCB_NETS[net]} "{net}")' if not library else ""
        x, y = float(row["dx_mm"]), flip*float(row["dy_mm"])
        drill_w, drill_h = row["drill_width_mm"], row["drill_height_mm"]
        layers = f'"{side}.Cu" "{side}.Mask" "{side}.Paste"'
        typ, drill, prim = "smd", "", ""
        if float(drill_w):
            typ, layers = "thru_hole", '"*.Cu" "*.Mask"'
            drill = f"(drill {drill_w})" if drill_w == drill_h else f"(drill oval {drill_w} {drill_h})"
        shape = {"RECT":"rect", "ELLIPSE":"circle", "OVAL":"oval"}.get(row["shape"], "custom")
        size = xy(row["width_mm"], row["height_mm"])
        if shape == "custom":
            x, y, prim = custom_pad(row["shape"], x, y)
            size = "0.1 0.1"
        result.append(f' (pad "{pin}" {typ} {shape} (at {xy(x,y)} {angle}) (size {size}) '
                      f'{drill} (layers {layers}) {link} {prim} (uuid "{uid(f"{ref}.pad{i}")}"))')
    for i, row in enumerate(HOLES[ref]):
        local = xy(row["dx_mm"], flip*float(row["dy_mm"]))
        d = row["diameter_mm"]
        result.append(f' (pad "" np_thru_hole circle (at {local} {angle}) (size {d} {d}) '
                      f'(drill {d}) (layers "*.Cu" "*.Mask") (uuid "{uid(f"{ref}.hole{i}")}"))')
    return "\n".join(result) + "\n)"


def outline():
    w, h, r = (BOARD[k + "_mm"] for k in ("width", "height", "radius"))
    points = [(r,0), (w-r,0), (w,r), (w,h-r), (w-r,h), (r,h), (0,h-r), (0,r)]
    d = r*(1-1/math.sqrt(2))
    mids = [(w-d,d), (w-d,h-d), (d,h-d), (d,d)]
    for i, start in enumerate(points):
        kind = "gr_line" if i%2 == 0 else "gr_arc"
        mid = "" if i%2 == 0 else f"(mid {board_xy(*mids[i//2])})"
        yield (f'({kind} (start {board_xy(*start)}) {mid} (end {board_xy(*points[(i+1)%8])}) '
               f'(stroke (width 0.05) (type default)) (layer "Edge.Cuts") (uuid "{uid(f"edge{i}")}"))')


def contour(path):
    # Interpolate signed circular arcs with <= 5 degree chords.
    x, y = path[0]
    yield board_xy(x, y)
    for point in path[1:]:
        a, b = point[-2:]
        if len(point) == 4 and point[1] and (x,y) != (a,b):
            check(point[0] == "arc", str(point))
            angle = math.radians(point[1])
            k = .5 / math.tan(angle / 2)
            cx, cy = (x+a)/2 - (b-y)*k, (y+b)/2 + (a-x)*k
            steps = math.ceil(abs(point[1])/5)
            for j in range(1, steps):
                t = angle*j/steps
                u, v = math.cos(t), math.sin(t)
                yield board_xy(cx+(x-cx)*u-(y-cy)*v, cy+(x-cx)*v+(y-cy)*u)
        yield board_xy(a, b)
        x, y = a, b


def area(i, a):
    net, layer, kind = a["net"], a["layer"], a["kind"]
    pts = " ".join(f"(xy {p})" for p in contour(a["path"]))
    if kind in ("fill", "teardrop"):
        ink = "0.00508" if kind == "fill" else "0"
        return (f'(gr_poly (pts {pts}) (stroke (width {ink}) (type default)) (fill yes) '
                f'(layer "{layer}") (net {NETS[net]}) (uuid "{uid(f"area{i}")}"))')
    layers = '(layers "*.Cu")' if layer == "all" else f'(layer "{layer}")'
    priority = 10 - a.get("order", 0)
    gap = "0.127"
    width = "0.1"
    extra = '(fill yes (thermal_gap 0.2) (thermal_bridge_width 0.2) (island_removal_mode 0))'
    if kind == "region":
        extra = ('(keepout (tracks allowed) (vias allowed) (pads allowed) '
                 '(copperpour not_allowed) (footprints allowed))')
    return (f'(zone (net {NETS[net]}) (net_name "{net}") {layers} (uuid "{uid(f"area{i}")}") '
            f'(name "{kind}_{i}") (hatch edge 0.5) (priority {priority}) '
            f'(connect_pads yes (clearance {gap})) (min_thickness {width}) '
            f'{extra} (polygon (pts {pts})))')


def pcb():
    yield '(kicad_pcb (version 20240108) (generator "desk")'
    total = sum(mm for _, mm in BOARD["stackup_mm"])
    yield f'(general (thickness {num(total)})) (paper "A4")'
    yield ('(layers (0 "F.Cu" signal) (1 "In1.Cu" signal) (2 "In2.Cu" signal) '
           '(31 "B.Cu" signal) (34 "B.Paste" user) (35 "F.Paste" user) '
           '(36 "B.SilkS" user) (37 "F.SilkS" user) (38 "B.Mask" user) '
           '(39 "F.Mask" user) (44 "Edge.Cuts" user) (48 "B.Fab" user) (49 "F.Fab" user))')
    yield "(setup (stackup"
    for i, (layer, mm) in enumerate(BOARD["stackup_mm"]):
        if layer == "dielectric":
            layer, kind = f"dielectric {i//2+1}", "core" if i == 3 else "prepreg"
        else:
            kind = "copper"
        yield f' (layer "{layer}" (type "{kind}") (thickness {mm}))'
    yield ") (pad_to_mask_clearance 0))"
    for net, index in PCB_NETS.items():
        yield f'(net {index} "{net}")'
    yield from outline()
    for ref in PLACED:
        yield footprint(ref)
    for i,t in enumerate(TRACKS):
        start = board_xy(t["x1_mm"], t["y1_mm"])
        end = board_xy(t["x2_mm"], t["y2_mm"])
        yield (f'(segment (start {start}) (end {end}) (width {t["width_mm"]}) '
               f'(layer "{t["layer"]}") (net {NETS[t["net"]]}) (uuid "{uid(f"track{i}")}"))')
    for i,v in enumerate(VIAS):
        yield (f'(via (at {board_xy(v["x_mm"],v["y_mm"])}) (size {v["diameter_mm"]}) '
               f'(drill {v["drill_mm"]}) (layers "F.Cu" "B.Cu") (net {NETS[v["net"]]}) '
               f'(uuid "{uid(f"via{i}")}"))')
    for i, obj in enumerate(BOARD["areas"]):
        yield area(i, obj)
    yield ")"


def project():
    return {
        "meta": {"filename": PROJECT + ".kicad_pro", "version": 1},
        "board": {"design_settings": {"rules": {
            "min_clearance": 0.1, "min_track_width": 0.1, "min_via_diameter": 0.4,
            "min_via_annular_width": 0.075, "min_through_hole_diameter": 0.2,
            "min_hole_to_hole": 0.2, "min_hole_clearance": 0.1, "min_copper_edge_clearance": 0.25,
        }}},
        "net_settings": {"classes": [{"name": "Default", "clearance": 0.1, "track_width": 0.1524,
                                       "via_diameter": 0.5588, "via_drill": 0.3048}]},
    }


ROOT_ID = uid("root")
STROKE = "(stroke (width 0.254) (type default))"


def effect(size=1.27, align="", hide=False):
    just = f"(justify {align})" if align else ""
    return f'(effects (font (size {size} {size})) {just} {"(hide yes)" if hide else ""})'


def prop(key, text, x, y, hidden=False):
    return f'(property "{key}" "{text}" (at {xy(x,y)} 0) {effect(hide=hidden)})'


def header(key, title):
    return [f'(kicad_sch (version 20231120) (generator "desk") (uuid "{key}") (paper "A3")',
            f'(title_block (title "RK3506G2  /  {title}") (rev "USB 5V"))']


def index_sheet():
    yield from header(ROOT_ID, "Design index")
    yield '(lib_symbols)'
    for y, text, size in [(26, "RK3506G2   /   USB-C   5 V", 4),
                          (37, "4-bit eMMC    ·    256 MB – 8 GB    ·    BOM example  8 GB", 2),
                          (228, "DAT0–3 active    /    DAT4–7 unused    /    C974 and C975 DNP", 1.8),
                          (238, "Reconstructed land patterns. Review drills, paste and copper before fabrication.", 1.8)]:
        yield f'(text "{text}" (at 31 {y} 0) {effect(size,"left")} (uuid "{uid(f"note{y}")}"))'
    for i, name in enumerate(BOARD["sheets"], 1):
        page_id = uid(f"sheet{i}")
        x, y = 31 + ((i-1) % 3)*124, 60 + ((i-1)//3)*33
        count = sum(int(p["sheet"]) == i for p in PLACED.values())
        yield (f'(sheet (at {x} {y}) (size 104 15) {STROKE} (fill (color 0 0 0 0)) '
               f'(uuid "{page_id}") (property "Sheetname" "{i:02d}   {name}" '
               f'(at {x} {y-2} 0) {effect(1.8,"left bottom")}) '
               f'(property "Sheetfile" "sheet-{i:02d}.kicad_sch" '
               f'(at {x} {y+17} 0) {effect(1.27,"left top")}) '
               f'(instances (project "{PROJECT}" (path "/{ROOT_ID}" (page "{i+1}")))))')
        yield (f'(text "{count} parts" (at {x+5} {y+7.5} 0) {effect(1.6,"left")} '
               f'(uuid "{uid(f"qty{i}")}"))')
    yield '(sheet_instances (path "/" (page "1")))'
    yield ')'


def layout(ref):
    n = len(PINS[ref])
    rows_high = (n+1)//2
    pitch = 2.54 if n > 80 or n == 2 else 3.81
    block = 25.4 if n > 2 else 5.08
    height = (rows_high+1)*pitch
    return block, height, pitch, rows_high


def pin_locations(ref):
    w, h, dy, rows_high = layout(ref)
    for i, pin in enumerate(PINS[ref]):
        direction = -1 if i < rows_high else 1
        yield pin, direction*(w+5.08), (i%rows_high+1)*dy - h/2


def definition(ref):
    part = "P_" + ref
    prefix = re.match("[A-Z]+", ref).group()
    w, h, _, _ = layout(ref)
    two = len(PINS[ref]) == 2 and prefix in ("C", "R", "L", "FB")
    yield (f'(symbol "Desk:{part}" (pin_names (offset 1.016) {"(hide yes)" if two else ""}) '
           f'(in_bom yes) (on_board yes) {prop("Reference",prefix,0,h/2+5.08)} '
           f'{prop("Value",value(ref),0,h/2+2.54)} {prop("Footprint",footprint_id(ref),0,0,True)}')
    yield f' (symbol "{part}_0_1"'
    if prefix == "C" and two:
        for side in (-1, 1):
            x = side*0.762
            for a,b in [((side*w,0),(x,0)), ((x,-2.54),(x,2.54))]:
                yield f'  (polyline (pts (xy {xy(*a)}) (xy {xy(*b)})) {STROKE} (fill (type none)))'
    else:
        hh = 1.27 if two else h/2
        yield f'  (rectangle (start {xy(-w,hh)}) (end {xy(w,-hh)}) {STROKE} (fill (type background)))'
    yield f' ) (symbol "{part}_1_1"'
    for pin, x, y in pin_locations(ref):
        function = short_name(pin)
        yield (f'  (pin passive line (at {xy(x,-y)} {0 if x<0 else 180}) (length 5.08) '
               f'(name "{function}" {effect(1.016)}) (number "{pin["number"]}" {effect(1.016)}))')
    yield ' ))'


def instance(ref, page_id, x, y):
    w, h, _, _ = layout(ref)
    dnp = PARTS[ref]["assembly"] == "DNP"
    yield (f'(symbol (lib_id "Desk:P_{ref}") (at {xy(x,y)} 0) (unit 1) (in_bom {"no" if dnp else "yes"}) '
           f'(on_board yes) (dnp {"yes" if dnp else "no"}) (uuid "{uid(ref)}")')
    yield prop("Reference", ref, x, y-h/2-5.08)
    yield prop("Value", value(ref), x, y-h/2-2.54)
    yield prop("Footprint", footprint_id(ref), x, y, True)
    yield prop("MPN", PARTS[ref]["mpn"], x, y, True)
    yield prop("LCSC", PARTS[ref]["lcsc"], x, y, True)
    for p in PINS[ref]:
        yield f' (pin "{p["number"]}" (uuid "{uid(ref+"."+p["number"])}"))'
    yield (f' (instances (project "{PROJECT}" (path "/{ROOT_ID}/{page_id}" '
           f'(reference "{ref}") (unit 1)))))')
    for pin, dx, dy in pin_locations(ref):
        key = ref+"."+pin["number"]
        at = xy(x+dx,y+dy)
        if not pin["net"]:
            yield f'(no_connect (at {at}) (uuid "{uid(key+"nc")}"))'
            continue
        label = xy(x+dx+(5.08 if dx>0 else -5.08), y+dy)
        yield (f'(wire (pts (xy {at}) (xy {label})) (stroke (width 0) (type default)) '
               f'(uuid "{uid(key+"wire")}"))')
        yield (f'(global_label "{pin["net"]}" (shape bidirectional) (at {label} {0 if dx>0 else 180}) '
               f'{effect(1.016, "left" if dx>0 else "right")} (uuid "{uid(key+"net")}"))')


def schematic(i, title):
    page_id = uid(f"sheet{i}")
    refs = [r for r in PLACED if int(PLACED[r]["sheet"]) == i]
    refs.sort(key=lambda ref: -len(PINS[ref]))
    yield from header(uid("file"+str(i)), title)
    yield '(lib_symbols'
    for ref in refs:
        yield from definition(ref)
    yield ')'
    yield (f'(text "{i:02d}  /  {title}" (at 24 20 0) {effect(2.5,"left")} '
           f'(uuid "{uid(f"title{i}")}"))')
    baseline = [38.1]*3
    for ref in refs:
        col = baseline.index(min(baseline))
        h = layout(ref)[1]
        yield from instance(ref, page_id, 76.2+132.08*col, baseline[col]+h/2)
        baseline[col] += h + 10.16
    check(max(baseline) <= 270, f"Sheet {i} overflow {baseline}")
    yield ')'


def libraries(folder):
    # Optional local files for editing generated land patterns and symbols in KiCad.
    pretty = folder / "Desk.pretty"
    pretty.mkdir(exist_ok=True)
    symbols = ['(kicad_symbol_lib (version 20231120) (generator "desk")']
    for ref in PLACED:
        write(pretty/f"Pads_{ref}.kicad_mod", footprint(ref, library=True))
        symbols.extend(line.replace('(symbol "Desk:', '(symbol "') for line in definition(ref))
    write(folder/"Desk.kicad_sym", "\n".join(symbols+[')']))
    for kind, extension in (("fp", "pretty"), ("sym", "kicad_sym")):
        table = (f'({kind}_lib_table (version 7) (lib (name "Desk") (type "KiCad") '
                 f'(uri "${{KIPRJMOD}}/Desk.{extension}") (options "") (descr "")))')
        write(folder/f"{kind}-lib-table", table)


def build(folder):
    folder.mkdir(exist_ok=True, parents=True)
    write(folder/(PROJECT+".kicad_pro"), json.dumps(project(), indent=2))
    write(folder/(PROJECT+".kicad_pcb"), "\n".join(pcb()))
    write(folder/(PROJECT+".kicad_sch"), "\n".join(index_sheet()))
    for index, title in enumerate(BOARD["sheets"], 1):
        write(folder/f"sheet-{index:02d}.kicad_sch", "\n".join(schematic(index, title)))




def verify(folder, cli):
    # Run against a private copy. KiCad diagnostics can contain absolute file paths.
    sch = str(folder/(PROJECT + ".kicad_sch"))
    pcb_file = str(folder/(PROJECT + ".kicad_pcb"))
    with tempfile.TemporaryDirectory() as td:
        netfile, drcfile, ercfile = [Path(td)/name for name in ("net.xml", "drc.json", "erc.json")]
        subprocess.run([cli, "sch", "export", "netlist", "--format", "kicadxml",
                        "-o", str(netfile), sch], check=True)
        actual = {}
        for net in ElementTree.parse(netfile).iter("net"):
            for node in net.iter("node"):
                name = net.get("name")
                key = node.get("ref"), node.get("pin")
                check(key not in actual, str(key))
                if name.startswith("unconnected-("):
                    check("no_connect" in node.get("pintype", ""), str(key))
                    name = ""
                actual[key] = name
        check(actual == LINKS, "Netlist differs from pins.csv")
        print(f"Matched {len(actual)} schematic pins including explicit no-connects")
        subprocess.run([cli, "sch", "erc", "--format", "json", "-o", str(ercfile), sch], check=True)
        erc = json.loads(ercfile.read_text(encoding="utf8"))
        faults = Counter(v["type"] for s in erc["sheets"] for v in s["violations"])
        print("ERC", dict(faults))
        subprocess.run([cli, "pcb", "drc", "--schematic-parity", "--refill-zones",
                        "--format", "json", "-o", str(drcfile), pcb_file], check=True)
        drc = json.loads(drcfile.read_text(encoding="utf8"))
        counts = Counter(v["type"] for v in drc["violations"])
        print("DRC", dict(counts))
        parity = drc["schematic_parity"]
        print("Schematic parity", dict(Counter(v["type"] for v in parity)))
        opens = drc["unconnected_items"]
        for error in opens:
            print("Open", [item["description"] for item in error["items"]])
        expected = {frozenset((uid(f"R{908+i}.pad{j}"), uid(f"U902.pad{k}")))
                    for i in range(3)
                    for j,p in enumerate(LANDS[f"R{908+i}"]) if p["number"] == "2"
                    for k,q in enumerate(LANDS["U902"]) if q["number"] == f"B{4+i}"}
        found = [frozenset(item["uuid"] for item in v["items"]) for v in opens]
        check(len(found) == 3 and set(found) == expected, "Changed unconnected endpoints")
        check(len(parity) == 20 and all(v["type"] == "net_conflict"
              and v["items"][0]["uuid"] == uid("fpU902") for v in parity), "Changed schematic parity")
        check(not faults, "ERC findings")
        check(counts == {"hole_clearance": 12, "via_dangling": 8, "copper_sliver": 2},
              "DRC differs from the KiCad 10.0.6 review baseline")
        print("Matches review baseline with known findings. See README before modification or fabrication.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, help="Write a project and local libraries to a new directory")
    parser.add_argument("--check", action="store_true", help="Compare packaged project against source tables")
    parser.add_argument("--verify", action="store_true", help="Check rebuilt netlist, ERC and DRC with KiCad 10")
    parser.add_argument("--cli", default="kicad-cli", help="KiCad CLI executable")
    args = parser.parse_args()
    validate()
    if args.out:
        args.out.mkdir(parents=True, exist_ok=False)
        build(args.out)
        libraries(args.out)
    if args.check or args.verify:
        with tempfile.TemporaryDirectory() as td:
            temp = Path(td)
            build(temp)
            if args.check:
                packaged = DATA.parent / "kicad"
                for f in temp.iterdir():
                    check(f.read_text(encoding="utf8") == (packaged/f.name).read_text(encoding="utf8"),
                          f"Different generated file: {f.name}")
                print("Packaged project matches source tables")
            if args.verify:
                libraries(temp)
                verify(temp, args.cli)


if __name__ == "__main__":
    main()

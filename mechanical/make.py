from design import *
from OCP.TopAbs import TopAbs_SOLID
import os, sys, time, itertools
from collections import Counter

for folder in ["STEP", "STL", "assembly", "data", "check"]:
    (ROOT / folder).mkdir(exist_ok=True)


def put(name, j):
    (ROOT / name).write_text(json.dumps(j, ensure_ascii=False, indent=2), "utf8")


def progress(*a):
    print(">>>", *a, flush=True)


def write_brep(n, s):
    BRepTools.Write_s(s, str(ROOT / "data" / (n + ".brep")))


def read(n):
    s = TopoDS_Shape()
    assert BRepTools.Read_s(s, str(ROOT / "data" / (n + ".brep")), BRep_Builder())
    return s


def mesh_ok(m):
    assert m.is_watertight and m.is_winding_consistent and m.volume > 0
    links = [[] for _ in m.faces]
    for a, b in m.face_adjacency:
        links[a].append(b)
        links[b].append(a)
    unseen = set(range(len(links)))
    q = [unseen.pop()]
    while q:
        for j in links[q.pop()]:
            if j in unseen:
                q.append(j)
                unseen.remove(j)
    assert not unseen


def print_shape(name, s):
    if name.startswith("01"):
        s = transform(s, [[1, 0, 0], [0, -1, 0], [0, 0, -1]])
    if name.startswith("02"):
        s = transform(s, [[0, 0, 1], [0, 1, 0], [-1, 0, 0]])
    if name.startswith(("07", "08")):
        s = transform(s, [[0, 0, 1], [0, 1, 0], [-1, 0, 0]])
    x, y, z, x1, y1, z1 = bounds(s)
    return move(s, -(x + x1) / 2, -(y + y1) / 2, -z)


creators = {
    "01_RearPod": back,
    "02_Key_x3": lambda: button(key_y[0]),
    "04_DisplayBezel": fascia,
    "05_DisplayBackplate": bridge,
    "06_Amber_Inlay": marker,
    "07_Stand_Deep": lambda: foot(stand_centres[0]),
    "08_Stand_Shallow": lambda: foot(stand_centres[1]),
    "09_FitGauge": coupon,
}
checks = {}
solids = {}
cache = "--cache" in sys.argv
for name, make in creators.items():
    progress(name)
    if cache and (ROOT / "data" / (name + ".brep")).exists():
        s = read(name)
    else:
        s = make()
        write_brep(name, s)
    assert BRepCheck_Analyzer(s).IsValid(), name
    i = TopExp_Explorer(s, TopAbs_SOLID)
    count = 0
    while i.More():
        count += 1
        i.Next()
    assert count == 1, (name, count)
    solids[name[:2]] = s
    print_file = ROOT / "STL" / (name + ".stl")
    stl(print_shape(name, s), print_file)
    m = trimesh.load_mesh(print_file, process=True)
    mesh_ok(m)
    checks[name] = {
        "valid_brep": True,
        "watertight": True,
        "single_solid": True,
        "consistent_normals": True,
        "volume_mm3": round(m.volume, 2),
        "size_mm": np.round(m.extents, 4).tolist(),
        "print_z_min": round(m.bounds[0, 2], 4),
    }
    step(s, ROOT / "STEP" / (name + ".step"))
put("check/print_meshes.json", checks)
graphite = (0.155, 0.185, 0.205)
ivory = (0.907, 0.865, 0.774)
gold = (0.976, 0.525, 0.147)
green = (0.072, 0.365, 0.26)
steel = (0.36, 0.4, 0.43)
pcb = pcba()
core = [("01_RearPod", solids["01"], graphite)]
core += [
    (n, button(y), gold if i == 0 else (0.64, 0.70, 0.70))
    for i, (n, y) in enumerate(zip(["Menu_401", "Down_403", "Up_402"], key_y))
]
core += [("RevF_BOARD_REFERENCE", pcb, green)]
core += [
    ("Corner_pad_%d" % i, box(x, y, pcb_z - 0.4, w, h, 0.4), (0.23, 0.29, 0.31))
    for i, (x, y, w, h) in enumerate(lands)
]
core += [
    ("Pod_M2_5x12_%d" % i, screw(x, y, seat_z, 12), steel)
    for i, (x, y) in enumerate(pillars)
]
glass = rrect(162.51, 67.9, 3.35, glass_z, 0.70, glass_x, glass_y)
tp = rrect(154.73, 60.9, 0.9, glass_z + 0.7, 0.43, glass_x - 0.38, glass_y)
lcd = rrect(155, 58.2, 0.8, glass_z + 1.13, 2.31, glass_x - 0.515, glass_y)
# Active rectangle is a preview layer. It is not another physical sheet.
active = rrect(147.46, 55.3, 0.62, glass_z - 0.022, 0.022, glass_x + 1.25, glass_y)
screen = [
    ("HD62002_glass", glass, (0.055, 0.077, 0.084)),
    ("GT911_sensor", tp, (0.185, 0.225, 0.24)),
    ("LCD_backlight", lcd, (0.34, 0.36, 0.38)),
    ("AA_preview", active, (0.06, 0.22, 0.24)),
]
tapes = [box(glass_x - 72, glass_y + v - 1.15, 2, 144, 2.3, 0.4) for v in (-32, 32)]
tapes += [box(glass_x + v - 1, glass_y - 25, 2, 2, 50, 0.4) for v in (-78.75, 79.45)]
screen += [("Edge_tape_%d" % i, s, (0.19, 0.21, 0.22)) for i, s in enumerate(tapes)]


# Reference flex only. Wide neck with IC stays straight, tail folds once.
# Thickness and curves illustrate an allocation, not a tooling profile.
def ribbon():
    neck = box(-20.0, glass_y - 16.25, 5.97, 15.245, 32.5, 0.16)
    ic = box(-19.6, glass_y - 5, 6.13, 8.3, 10, 0.96)
    p = [(-20.0, 6.05), (-21.3, 6.05)]
    for a in np.linspace(-math.pi / 2, -3 * math.pi / 2, 33)[1:]:
        p.append((-21.3 + 1.93 * math.cos(a), 7.98 + 1.93 * math.sin(a)))
    p += [
        (-13.3, 9.91),
        (-12.1, 9.95),
        (-11.5, 10.05),
        (-10.7, 10.35),
        (-4.2, 14.4),
        (-3.4, 14.75),
        (-2.5, 14.85),
        (0.05, 14.85),
    ]

    # Both sides follow a unit normal to the centerline.
    def offset(i, sgn):
        x, z = p[i]
        a, b = p[max(i - 1, 0)]
        c, d = p[min(i + 1, len(p) - 1)]
        l = math.hypot(c - a, d - b)
        return (x - sgn * 0.08 * (d - b) / l, z + sgn * 0.08 * (c - a) / l)

    profile = [offset(i, 1) for i in range(len(p))] + [
        offset(i, -1) for i in range(len(p) - 1, -1, -1)
    ]
    band = transform(
        polygon(profile, -10.25, 20.5),
        [[1, 0, 0], [0, 0, -1], [0, 1, 0]],
        (0, glass_y, 0),
    )
    return compound([neck, ic, band]), 15.245 + sum(
        math.dist(a, b) for a, b in zip(p, p[1:])
    )


flex, flex_len = ribbon()
screen.append(("FPC_route_APPROX", flex, (0.764, 0.397, 0.13)))
display_parts = (
    core
    + [
        ("04_DisplayBezel", solids["04"], ivory),
        ("05_DisplayBackplate", solids["05"], (0.58, 0.63, 0.62)),
        ("06_Amber_Inlay", solids["06"], gold),
    ]
    + screen
)
display_parts += [
    ("Panel_M2_5x8_%d" % i, screw(x, y, 12.6, 8), steel)
    for i, (x, y) in enumerate(outer_bolts)
]
display_parts += [
    ("07_Stand_Deep", solids["07"], graphite),
    ("08_Stand_Shallow", solids["08"], graphite),
]


def intersect(a, b):
    op = BRepAlgoAPI_Common(a, b)
    op.Build()
    assert op.IsDone()
    return abs(volume(op.Shape()))


def prox(b, c):
    return all(min(b[i + 3], c[i + 3]) - max(b[i], c[i]) > 0.00001 for i in range(3))


def coverage(items):
    pairs = {}
    bb = {n: bounds(s) for n, s, c in items}
    for (a, p, _), (b, q, _) in itertools.combinations(items, 2):
        if {a, b} <= set(n for n, s, c in screen if n != "FPC_route_APPROX") and (
            a == "AA_preview" or b == "AA_preview"
        ):
            continue
        if not prox(bb[a], bb[b]):
            continue
        # Pilot diameters intentionally undersize. Screw threads cut into the pilots.
        if ("Pod_M" in a or "Pod_M" in b) and any("Backplate" in k for k in (a, b)):
            continue
        if ("Panel_M" in a or "Panel_M" in b) and "04_DisplayBezel" in (a, b):
            continue
        pairs[(a, b)] = (p, q)
    return pairs


progress("Intersections")
pairs = coverage(display_parts)
audit = []
for (a, b), (p, q) in pairs.items():
    v = intersect(p, q)
    audit.append([a, b, round(v, 6)])
    if v > 0.001:
        progress("INTERFERENCE", a, b, v)
# Physical clear paths for selected plug bodies, microphone inlet and tool access.
for label, tool in [
    ("USB_13.8x7.4", aperture_y(usb, usb_z, 13.8, 7.4, -24, 23.5)),
    ("UART_11x7", aperture_x(place["U1"]["y"], pcb_z + 3.7, 11, 7, -25, 25)),
    ("SPK_11x7", aperture_y(46.863, pcb_z + 4, 11, 7, 60.2, 24)),
    ("MIC_duct", box(micx - 2.35, micy - 0.5, 13.5, 4.7, 14, 1.8)),
    ("ANT_coax", axis_y(61.341, 58, pcb_z + 4.15, 1.15, 14)),
] + [("tool_%d" % i, axis_y(x, 60.26, key_z, 1.15, 19)) for i, x in enumerate(debug_x)]:
    for n, s, c in display_parts:
        if n == "RevF_BOARD_REFERENCE" or not prox(bounds(s), bounds(tool)):
            continue
        v = intersect(s, tool)
        audit.append([label, n, round(v, 6)])
        if v > 0.001:
            progress("ACCESS", label, n, v)
bad = [r for r in audit if r[-1] > 0.001]
put(
    "check/fit.json",
    {
        "unit": "mm",
        "overlap_volume_unit": "mm3",
        "tested": len(audit),
        "failed": bad,
        "pcb_model": "bare substrate only",
        "pcb_delta_Z": pcb_z,
        "flex_approx_mm_excluding_mating": round(flex_len, 2),
        "bounds_rejection_then_brep": audit,
        "limits": [
            "Intentional thread/pilot intersections excluded.",
            "No real cable flex, optical alignment, thermal or acoustic testing.",
            "No component, plug latch or wire models included.",
        ],
    },
)
progress("tested", len(audit), "bad", len(bad), "flex", flex_len)
if bad:
    raise SystemExit(2)


def explode(parts):
    for n, s, c in parts:
        d = -29 if n.startswith(("04_", "06_")) else 0
        if n.startswith("05_"):
            d = 18
        elif n.startswith("Corner"):
            d = 25
        elif n.startswith("RevF"):
            d = 37
        elif n.startswith(("Menu", "Up", "Down")):
            d = 38
        elif n.startswith("01_"):
            d = 62
        elif n.startswith("Pod_M"):
            d = 76
        elif n.startswith("Panel_M"):
            d = 38
        elif n.startswith(("07_", "08_", "FPC_")):
            continue
        yield n, move(s, z=d), c


def output(name, items):
    progress("assembly", name)
    assembly(items, ROOT / "assembly" / (name + ".step"), "RK3506G2 RevF / " + name)


def save_scene(name, items):
    rec = {}
    for i, (n, s, c) in enumerate(items):
        f = ROOT / "data" / (n + ".stl")
        stl(s, f)
        rec[n] = c
    put("data/" + name + ".json", rec)


save_scene("desk", display_parts)
output("RevF_Desk", display_parts)
output("RevF_Exploded", list(explode(display_parts)))
progress("done")

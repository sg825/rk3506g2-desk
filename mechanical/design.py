"""RevF enclosure / mm. Coordinates are in the rear view of the device.
Board (0,0) is the USB / user-key corner. The display is at z=0.
Rebuild with OCP 8.0.1, numpy and trimesh (see instructions).
"""

from geom import *
from OCP.BRepFilletAPI import BRepFilletAPI_MakeFillet
from OCP.TopExp import TopExp_Explorer
from OCP.TopAbs import TopAbs_EDGE
from OCP.TopoDS import TopoDS
from OCP.BRepAlgoAPI import BRepAlgoAPI_Common
from OCP.BRepPrimAPI import BRepPrimAPI_MakeCone
from OCP.gp import gp_Ax2, gp_Dir, gp_Pnt

ROOT = pathlib.Path(__file__).resolve().parent
info = json.loads((ROOT / "geometry.json").read_text("utf8"))
place = info["locations_mm"]
assert info["pcb_mm"][:2] == [70, 60]
pcb_z = 16.2
board_top = pcb_z + info["pcb_mm"][2]
lid_z = 12.6
parting = 10.6
back_z = 26.8
inner = 24.6
seat_z = 24.1
# The screen backplate doubles as the floor of the electronics pod.
pillars = [(-10.35, 0.75), (-10.35, 60.25), (74.35, 0.75), (74.35, 60.25)]
lands = [
    (0.9, 0.75, 3.8, 3.7),
    (0.9, 56.45, 3.8, 2.97),
    (65.6, 0.75, 3.7, 3.7),
    (65.6, 55.6, 3.7, 3.6),
]
outer_bolts = [(-20, 2), (-20, 76), (89, 1.5), (89, 78.95), (162, 2), (162, 76)]
key_y = [place[n]["y"] for n in ("SW401", "SW403", "SW402")]
debug_x = [place[n]["x"] for n in ("SW902", "SW903", "SW901")]
usb = place["USB6"]["x"]
micx, micy = info["mic_hole_mm"]
glass_x, glass_y = 76.5, place["J801"]["y"]
# 0.5 mm perimeter foam compressed to 0.4, 2.0 mm face.
glass_z = 2.4
key_z = pcb_z + 3.286155
usb_z = pcb_z + 3.16616
plunger_tip = -0.44
head_radius = 2.75
pilot = 1.04
through = 1.47
stand_centres = (-2.5, 138)


def soft_block(x0, y0, x1, y1, r, z, t, face, fr):
    a = rrect(x1 - x0, y1 - y0, r, z, t, (x0 + x1) / 2, (y0 + y1) / 2)
    op = BRepFilletAPI_MakeFillet(a)
    it = TopExp_Explorer(a, TopAbs_EDGE)
    while it.More():
        e = TopoDS.Edge(it.Current())
        bb = bounds(e)
        if abs(bb[2] - face) < 0.001 and abs(bb[5] - face) < 0.001:
            op.Add(fr, e)
        it.Next()
    op.Build()
    assert op.IsDone()
    return op.Shape()


def axis_x(x, y, z, r, d):
    return cyl(x, y, z, r, d, (1, 0, 0))


def axis_y(x, y, z, r, d):
    return cyl(x, y, z, r, d, (0, 1, 0))


def cone(x, y, z, a, b, h, axis=(0, 0, 1)):
    return BRepPrimAPI_MakeCone(gp_Ax2(gp_Pnt(x, y, z), gp_Dir(*axis)), a, b, h).Shape()


def slab(z, d):
    return rrect(196, 86, 7, z, d, 71, 39)


def pod(z, d):
    return rrect(94, 69, 5, z, d, 32, 30.5)


def panel_features(s):
    for x, y in pillars:
        s = fuse(s, cyl(x, y, lid_z - 0.2, 3.18, 5.9))
        s = cut(s, cyl(x, y, 11.65, pilot, 7.25), cone(x, y, 17.8, pilot, 1.48, 0.54))
    for x, y, w, h in lands:
        s = fuse(s, box(x, y, lid_z - 0.18, w, h, pcb_z - 0.40 - lid_z + 0.18))
    return simplify(s)


def back():
    s = soft_block(-15, -4, 79, 65, 5, lid_z, back_z - lid_z, back_z, 1.6)
    s = cut(s, rrect(89.6, 64.6, 2.8, 12.2, inner - 12.2, 32, 30.5))
    for x, y in pillars:
        s = fuse(s, cyl(x, y, 18.3, 3.22, inner - 18.3 + 0.2))
        s = cut(s, cyl(x, y, 18, through, 10), cyl(x, y, seat_z, head_radius, 3))
    for x, y, w, h in lands:
        s = fuse(s, box(x, y, board_top, w, h, inner - board_top + 0.2))
    # Deliberately offset from component pads; 0.30 mm edge clearance.
    for xx in (2.75, 67.5):
        for yy in (-1.90, 60.3):
            s = fuse(s, box(xx - 2, yy, 14.75, 4, 1.60, 10.05))
    for xx in (-2.15, 70.3):
        for yy in (1.1, 56.6):
            s = fuse(s, box(xx, yy, 14.75, 1.85, 2.55, 10.05))
    # Clearance sockets register the two lids, including in the corner radii.
    for x, y in pillars:
        s = cut(
            s,
            cyl(x, y, lid_z - 0.1, 3.50, 18.3 - lid_z + 0.1),
            cyl(x, y, seat_z, head_radius, 3),
        )
    # Cable overmould clearance, screw access, service header, speaker and antenna.
    s = cut(
        s,
        aperture_y(usb, usb_z, 15.4, 8.6, -5, 5.4),
        aperture_x(place["U1"]["y"], pcb_z + 3.7, 13.5, 8.5, -16, 6),
        aperture_y(place["J1001"]["x"], pcb_z + 4.0, 12.8, 8.0, 61, 5),
        axis_y(place["J951"]["x"], 61, pcb_z + 4.15, 2.22, 5),
    )
    for x in debug_x:
        s = cut(s, axis_y(x, 61.9, key_z, 1.72, 4.2))
    # Open side duct into the 3.6 mm channel *below* the PCB. No rear-facing fake hole.
    s = cut(s, aperture_y(micx, 14.38, 8.6, 2.78, 61.1, 5.2))
    # Independent actuator guides. No bore crosses the PCB loading path.
    for y in key_y:
        s = fuse(s, box(-13.0, y - 2.78, key_z - 2.85, 4.2, 5.56, inner - key_z + 3.05))
        s = cut(s, axis_x(-16, y, key_z, 1.95, 9.0))
    # Three fluted banks with a solid perimeter. The left pilot is over LED1.
    for i in range(13):
        x = 8.5 + i * 4.4
        for cy, l in [
            (21.3, 15.5 + min(4, i, 12 - i) * 1.8),
            (43.6, 10.2 + min(4, i, 12 - i) * 1.6),
        ]:
            s = cut(s, rrect(2.1, l, 1.04, inner - 0.3, 3, x, cy))
    s = cut(s, cyl(place["LED1"]["x"], place["LED1"]["y"], inner - 0.1, 1.15, 2.7))
    return simplify(s)


def button(y):
    a = axis_x(-16.55, y, key_z, 1.64, plunger_tip + 16.55)
    a = fuse(
        a,
        cone(-8.80, y, key_z, 2.51, 1.64, 1.03, (1, 0, 0)),
        axis_x(-8.80, y, key_z, 2.51, 0.52),
    )
    return simplify(a)


def fascia():
    s = soft_block(-27, -4, 169, 82, 7, 0, parting, 0, 1.65)
    s = cut(
        s,
        rrect(191.6, 81.6, 4.8, 2, 10, 71, 39),
        rrect(154, 60, 2.4, -0.5, 4, glass_x + 0.75, glass_y),
    )
    # Narrow hairline reveal just outside window; uninterrupted foam land on inner face.
    groove = cut(
        rrect(157.8, 63.8, 4, -0.1, 0.60, glass_x + 0.75, glass_y),
        rrect(156.05, 62.05, 3.12, -0.3, 1, glass_x + 0.75, glass_y),
    )
    s = cut(s, groove)
    # Small fluted ornament alongside the glass; blind, cannot expose the FPC.
    for i in range(11):
        w = [3.8, 5.4, 8, 12, 8, 4.6, 7.8, 10.6, 7.4, 5.5, 3.8][i]
        s = cut(s, rrect(w, 1.72, 0.85, -0.25, 1.1, -15.45, glass_y + 3.15 * (i - 5)))
    # Contrasting press-in marker is retained by a dab of adhesive.
    s = cut(s, rrect(8.5, 3.5, 1.70, -0.3, 1.45, -15.45, 13))
    # Edge locators for 0.35 mm fit each side; optical stack is never loaded.
    for x in (12, 70, 138):
        for y in (glass_y - 33.95 - 0.35 - 1.8, glass_y + 33.95 + 0.35):
            s = fuse(s, box(x - 4, y, 1.85, 8, 1.8, 1.7))
    for y in (17.6, 64.6):
        for x in (glass_x - 81.255 - 0.35 - 1.8, glass_x + 81.255 + 0.35):
            s = fuse(s, box(x, y - 3, 1.85, 1.8, 6, 1.7))
    for x, y in outer_bolts:
        s = fuse(s, cyl(x, y, 1.8, 3.0, 8.8))
        s = cut(s, cyl(x, y, 3.0, pilot, 8), cone(x, y, 10.1, pilot, 1.5, 0.54))
    return simplify(s)


def bridge():
    s = slab(parting, 2)
    # Two-depth passage: the long straight flex/IC section is in the face cavity,
    # the return bend rises into the pod through this opening, not through the glass.
    s = cut(s, rrect(20.0, 27.1, 1.55, 9.9, 3.2, -1.8, glass_y))
    for x, y in outer_bolts:
        s = cut(s, cyl(x, y, 10, through, 3.2))
    s = panel_features(s)
    # Small posterior vents in the open half of the shell, clear of screen and tape.
    for i in range(11):
        length = 11 + 3.2 * min(i, 10 - i)
        s = cut(s, rrect(2.1, length, 1.04, 10.35, 2.7, 102.5 + 4.3 * i, 41.5))
    return simplify(s)


def marker():
    return rrect(8, 3, 1.48, -0.15, 1.15, -15.45, 13)


def foot(x):
    # y = height along the display, z = depth. Feet are printed on their flat sides.
    # After rotating the assembled case by 14 degrees both soles are horizontal.
    a = math.radians(14)

    def floor(z):
        return -4 - 44 / math.cos(a) + z * math.tan(a)

    depth = 26.8 if x == stand_centres[0] else 12.6
    zy = [
        (-19, floor(-19)),
        (68, floor(68)),
        (68, floor(68) + 4.3),
        (60, floor(60) + 4.3),
        (depth + 4.1, 13),
        (depth + 0.45, 13),
        (depth + 0.45, -4),
        (-0.45, -4),
        (-0.45, 2),
        (-4, 2),
        (-4, -10),
        (-13, floor(-13) + 5.2),
        (-19, floor(-19) + 4.7),
    ]

    # A triangular brace, made as part of the foot.
    def extr(points, w, dx):
        return transform(
            polygon([(y, z) for z, y in points], dx, w),
            [[0, 0, 1], [1, 0, 0], [0, 1, 0]],
        )

    s = extr(zy, 9, x - 4.5)
    q = depth + 8
    s = cut(s, extr([(q, -5), (49, floor(49) + 9), (q, floor(q) + 9)], 11, x - 5.5))
    return simplify(s)


def coupon():
    a = rrect(49, 22, 3, 0, 4)
    for x, r in [(-18, 1.0), (-10, 1.04), (-2, 1.1), (6, 1.47), (14, 1.95)]:
        a = cut(a, cyl(x, 4, -0.1, r, 4.2))
    a = cut(
        a,
        rrect(15.4, 8.6, 1.2, -0.1, 4.2, -9.5, -4.45),
        rrect(8.5, 3.5, 1.70, 2.85, 1.4, 12, -4.45),
    )
    return a


def screw(x, y, seat, length):
    return simplify(
        fuse(cyl(x, y, seat - length, 1.25, length), cyl(x, y, seat, 2.27, 1.85))
    )


def pcba():
    # Bare board only. Do not infer populated clearances from this proxy.
    panel = rrect(70, 60, 2, pcb_z, info["pcb_mm"][2], 35, 30)
    return cut(panel, cyl(micx, micy, pcb_z - 0.1, 0.30, info["pcb_mm"][2] + 0.2))

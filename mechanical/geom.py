import json, math, pathlib, shutil, zipfile, xml.etree.ElementTree as ET
import numpy as np
from OCP.gp import gp_Pnt, gp_Vec, gp_Dir, gp_Ax2, gp_Ax1, gp_Trsf
from OCP.BRep import BRep_Builder
from OCP.TopoDS import TopoDS_Shape, TopoDS_Compound
from OCP.BRepPrimAPI import (
    BRepPrimAPI_MakeBox,
    BRepPrimAPI_MakeCylinder,
    BRepPrimAPI_MakePrism,
    BRepPrimAPI_MakeCone,
)
from OCP.BRepBuilderAPI import (
    BRepBuilderAPI_MakeEdge,
    BRepBuilderAPI_MakeWire,
    BRepBuilderAPI_MakeFace,
    BRepBuilderAPI_Transform,
)
from OCP.BRepAlgoAPI import BRepAlgoAPI_Cut, BRepAlgoAPI_Fuse, BRepAlgoAPI_Common
from OCP.GC import GC_MakeArcOfCircle
from OCP.BRepTools import BRepTools
from OCP.BRepCheck import BRepCheck_Analyzer
from OCP.BRepGProp import BRepGProp
from OCP.GProp import GProp_GProps
from OCP.Bnd import Bnd_Box
from OCP.BRepBndLib import BRepBndLib
from OCP.BRepMesh import BRepMesh_IncrementalMesh
from OCP.StlAPI import StlAPI_Writer
from OCP.STEPCAFControl import STEPCAFControl_Writer
from OCP.STEPControl import STEPControl_Writer, STEPControl_AsIs
from OCP.TDocStd import TDocStd_Document
from OCP.TCollection import TCollection_ExtendedString
from OCP.TDataStd import TDataStd_Name
from OCP.XCAFDoc import XCAFDoc_DocumentTool, XCAFDoc_ColorGen
from OCP.TopLoc import TopLoc_Location
from OCP.Quantity import Quantity_Color, Quantity_TOC_RGB
from OCP.ShapeUpgrade import ShapeUpgrade_UnifySameDomain
import trimesh


def box(x, y, z, w, h, d):
    return BRepPrimAPI_MakeBox(gp_Pnt(x, y, z), w, h, d).Shape()


def cyl(x, y, z, r, h, direction=(0, 0, 1)):
    return BRepPrimAPI_MakeCylinder(
        gp_Ax2(gp_Pnt(x, y, z), gp_Dir(*direction)), r, h
    ).Shape()


def polygon(points, z, h):
    w = BRepBuilderAPI_MakeWire()
    for a, b in zip(points, points[1:] + points[:1]):
        w.Add(
            BRepBuilderAPI_MakeEdge(gp_Pnt(a[0], a[1], z), gp_Pnt(b[0], b[1], z)).Edge()
        )
    return BRepPrimAPI_MakePrism(
        BRepBuilderAPI_MakeFace(w.Wire()).Face(), gp_Vec(0, 0, h)
    ).Shape()


def hexagon(x, y, z, af, h):
    r = af / math.sqrt(3)
    return polygon(
        [
            (
                x + r * math.cos(math.radians(30 + 60 * i)),
                y + r * math.sin(math.radians(30 + 60 * i)),
            )
            for i in range(6)
        ],
        z,
        h,
    )


def rrect(w, h, r, z, d, cx=0, cy=0):
    # Exact tangent lines and quarter circles, not polygonal approximations.
    ax, ay = w / 2, h / 2
    wire = BRepBuilderAPI_MakeWire()
    corners = [
        (ax - r, -ay + r, -90, 0),
        (ax - r, ay - r, 0, 90),
        (-ax + r, ay - r, 90, 180),
        (-ax + r, -ay + r, 180, 270),
    ]

    def pt(x, y, a):
        return gp_Pnt(
            cx + x + r * math.cos(math.radians(a)),
            cy + y + r * math.sin(math.radians(a)),
            z,
        )

    for i, (x, y, a, b) in enumerate(corners):
        wire.Add(
            BRepBuilderAPI_MakeEdge(
                GC_MakeArcOfCircle(
                    pt(x, y, a), pt(x, y, (a + b) / 2), pt(x, y, b)
                ).Value()
            ).Edge()
        )
        nx, ny, na, nb = corners[(i + 1) % 4]
        wire.Add(BRepBuilderAPI_MakeEdge(pt(x, y, b), pt(nx, ny, na)).Edge())
    return BRepPrimAPI_MakePrism(
        BRepBuilderAPI_MakeFace(wire.Wire()).Face(), gp_Vec(0, 0, d)
    ).Shape()


def cut(a, *bs):
    for b in bs:
        op = BRepAlgoAPI_Cut(a, b)
        op.Build()
        assert op.IsDone()
        a = op.Shape()
    return a


def fuse(*ss):
    a = ss[0]
    for b in ss[1:]:
        op = BRepAlgoAPI_Fuse(a, b)
        op.Build()
        assert op.IsDone()
        a = op.Shape()
    return a


def compound(ss):
    b = BRep_Builder()
    s = TopoDS_Compound()
    b.MakeCompound(s)
    for p in ss:
        b.Add(s, p)
    return s


def transform(s, matrix, translation=(0, 0, 0)):
    m = np.array(matrix, float)
    t = gp_Trsf()
    t.SetValues(
        *[float(v) for row, offset in zip(m, translation) for v in [*row, offset]]
    )
    return BRepBuilderAPI_Transform(s, t, False).Shape()


def move(s, x=0, y=0, z=0):
    return transform(s, np.eye(3), (x, y, z))


def volume(s):
    p = GProp_GProps()
    BRepGProp.VolumeProperties_s(s, p)
    return p.Mass()


def bounds(s):
    b = Bnd_Box()
    BRepBndLib.AddOptimal_s(s, b, False, False)
    return [
        f() for f in [b.GetXMin, b.GetYMin, b.GetZMin, b.GetXMax, b.GetYMax, b.GetZMax]
    ]


def simplify(s):
    u = ShapeUpgrade_UnifySameDomain(s, True, True, True)
    u.Build()
    return u.Shape()


def stl(s, path):
    BRepMesh_IncrementalMesh(s, 0.025, False, 0.13, True)
    w = StlAPI_Writer()
    w.ASCIIMode = False
    assert w.Write(s, str(path))


def step(s, path):
    w = STEPControl_Writer()
    w.Transfer(s, STEPControl_AsIs)
    assert int(w.Write(str(path))) == 1


def assembly(items, path, title):
    doc = TDocStd_Document(TCollection_ExtendedString("MDTV-XCAF"))
    st = XCAFDoc_DocumentTool.ShapeTool_s(doc.Main())
    ct = XCAFDoc_DocumentTool.ColorTool_s(doc.Main())
    top = st.NewShape()
    st.SetShape(top, compound([]))
    TDataStd_Name.Set_s(top, TCollection_ExtendedString(title))
    for name, s, color in items:
        lab = st.AddShape(s, False)
        TDataStd_Name.Set_s(lab, TCollection_ExtendedString(name))
        ct.SetColor(lab, Quantity_Color(*color, Quantity_TOC_RGB), XCAFDoc_ColorGen)
        inst = st.AddComponent(top, lab, TopLoc_Location())
        TDataStd_Name.Set_s(inst, TCollection_ExtendedString(name))
    st.UpdateAssemblies()
    w = STEPCAFControl_Writer()
    w.SetNameMode(True)
    w.SetColorMode(True)
    assert w.Transfer(doc, STEPControl_AsIs)
    assert int(w.Write(str(path))) == 1


def aperture_x(y, z, w, h, x=32, length=12):
    s = rrect(w, h, 1.4, 0, length)
    return transform(s, [[0, 0, 1], [1, 0, 0], [0, 1, 0]], (x, y, z))


def aperture_y(x, z, w, h, y=-94, length=10):
    s = rrect(w, h, 1.2, 0, length)
    return transform(s, [[1, 0, 0], [0, 0, 1], [0, -1, 0]], (x, y, z))

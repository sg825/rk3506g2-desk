"""Export independent objects in the core 3MF format; inspect saved triangles."""

from pathlib import Path
import json, zipfile, itertools
import xml.etree.ElementTree as ET
import numpy as np
import trimesh

root = Path(__file__).resolve().parent
dst = root / "3MF"
dst.mkdir(exist_ok=True)
ns = "http://schemas.microsoft.com/3dmanufacturing/core/2015/02"
ET.register_namespace("", ns)
jobs = {
    "Desk_1_Frame": [(4, 110, 57), (5, 110, 151)],
    "Desk_2_Pod_and_feet": [
        (1, 58, 59),
        (7, 61, 145),
        (8, 159, 145),
        (6, 145, 51),
        (2, 135, 76),
        (2, 147, 76),
        (2, 159, 76),
    ],
    "Gauge": [(9, 110, 110)],
}
report = {}
for title, layout in jobs.items():
    model = ET.Element(
        "{" + ns + "}model", unit="millimeter", attrib={"xml:lang": "en-US"}
    )
    res = ET.SubElement(model, "resources")
    build = ET.SubElement(model, "build")
    for k, (num, x, y) in enumerate(layout, 1):
        path = next((root / "STL").glob("%02d_*.stl" % num))
        m = trimesh.load_mesh(path, process=True)
        c = m.bounds.mean(axis=0)
        m.apply_translation([x - c[0], y - c[1], -m.bounds[0, 2]])
        obj = ET.SubElement(
            res,
            "object",
            id=str(k),
            type="model",
            name=path.stem.replace("_x3", "") + "_%02d" % k,
        )
        me = ET.SubElement(obj, "mesh")
        vs = ET.SubElement(me, "vertices")
        ts = ET.SubElement(me, "triangles")
        for a, b, c in m.vertices:
            ET.SubElement(vs, "vertex", x="%.6f" % a, y="%.6f" % b, z="%.6f" % c)
        for a, b, c in m.faces:
            ET.SubElement(ts, "triangle", v1=str(a), v2=str(b), v3=str(c))
        ET.SubElement(build, "item", objectid=str(k))
    out = dst / (title + ".3mf")
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED, compresslevel=6) as z:
        z.writestr(
            "3D/3dmodel.model",
            ET.tostring(model, encoding="utf8", xml_declaration=True).replace(
                b"encoding='utf8'", b"encoding='utf-8'"
            ),
        )
        z.writestr(
            "[Content_Types].xml",
            '<?xml version="1.0" encoding="UTF-8"?><Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types"><Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/><Default Extension="model" ContentType="application/vnd.ms-package.3dmanufacturing-3dmodel+xml"/></Types>',
        )
        z.writestr(
            "_rels/.rels",
            '<?xml version="1.0" encoding="UTF-8"?><Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships"><Relationship Target="/3D/3dmodel.model" Id="rel0" Type="http://schemas.microsoft.com/3dmanufacturing/2013/01/3dmodel"/></Relationships>',
        )
    with zipfile.ZipFile(out) as z:
        assert z.testzip() is None
        xml = ET.fromstring(z.read("3D/3dmodel.model"))
        objs = xml.findall(".//{*}object")
        bb = []
        assert len(objs) == len(layout) == len(xml.findall(".//{*}item"))
        for obj in objs:
            v = np.array(
                [
                    [float(x.get(i)) for i in ("x", "y", "z")]
                    for x in obj.findall(".//{*}vertex")
                ]
            )
            f = np.array(
                [
                    [int(x.get(i)) for i in ("v1", "v2", "v3")]
                    for x in obj.findall(".//{*}triangle")
                ]
            )
            m = trimesh.Trimesh(v, f, process=False)
            assert m.is_watertight and m.is_winding_consistent and m.volume > 0
            assert (
                abs(m.bounds[0, 2]) < 0.00001
                and np.all(m.bounds[0, :2] > 3)
                and np.all(m.bounds[1, :2] < 217)
            )
            bb.append(m.bounds)
        for a, b in itertools.combinations(bb, 2):
            assert np.any(np.maximum(a[0], b[0])[:2] - np.minimum(a[1], b[1])[:2] > 2)
        report[title] = {
            "items": len(objs),
            "plate_bounds_mm": np.round(
                [np.min(bb, axis=(0, 1)), np.max(bb, axis=(0, 1))], 3
            ).tolist(),
            "watertight": True,
            "spacing_over_2_mm": True,
        }
print(report)
(root / "check/plates.json").write_text(json.dumps(report, indent=2), "utf8")

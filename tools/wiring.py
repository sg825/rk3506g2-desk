"""Build the offline pin and trace browser. No runtime server or third-party assets."""

import csv
import json
from pathlib import Path

root = Path(__file__).resolve().parents[1]
src = root / "hardware/data"


def rows(name):
    with (src / (name + ".csv")).open(encoding="utf-8-sig", newline="") as file:
        return list(csv.DictReader(file))


def generate():
    parts = {}
    for line in rows("bom"):
        for ref in line["refs"].split():
            parts[ref] = [line[k] for k in ("mpn", "lcsc", "value", "assembly")]
    for line in rows("placement"):
        parts[line["ref"]] += [
            line["sheet"],
            float(line["x_mm"]),
            float(line["y_mm"]),
            line["layer"],
            float(line["angle_deg"]),
        ]
    pins = rows("pins")
    keys = {(r["ref"], r["number"]): i for i, r in enumerate(pins)}
    doc = dict(
        parts=parts,
        sheets=json.loads((src / "board.json").read_text("utf8"))["sheets"],
        pins=[[x[k] for k in ("ref", "number", "function", "net")] for x in pins],
        pads=[
            [keys[r["ref"], r["number"]]]
            + [float(r[k]) for k in ("dx_mm", "dy_mm", "width_mm", "height_mm")]
            for r in rows("lands")
        ],
        tracks=[
            [r["net"]]
            + [float(r[k]) for k in ("x1_mm", "y1_mm", "x2_mm", "y2_mm", "width_mm")]
            for r in rows("tracks")
        ],
    )
    data = json.dumps(doc, ensure_ascii=False, separators=(",", ":")).replace(
        "<", "\\u003c"
    )
    tpl = Path(__file__).with_name("wiring.template.html").read_text(encoding="utf8")
    out = root / "docs/wiring.html"
    out.write_bytes(tpl.replace("/*BOARD*/null", data).encode("utf8"))
    print(len(parts), "parts,", len(pins), "contacts,", out.name)


if __name__ == "__main__":
    generate()

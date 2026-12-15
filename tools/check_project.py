"""Fast, offline cross-checks. Standard library only. Run from any directory."""

import csv
import json
from pathlib import Path
from zipfile import ZipFile
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
MECH = ROOT / "mechanical"
DATA = ROOT / "hardware/data"


def table(name):
    with (DATA / (name + ".csv")).open(encoding="utf-8-sig", newline="") as stream:
        return list(csv.DictReader(stream))


def load(p):
    return json.loads((MECH / p).read_text(encoding="utf-8"))


def check(ok, message):
    if not ok:
        raise ValueError(message)


def hardware():
    placed = {r["ref"]: r for r in table("placement")}
    refs = []
    for row in table("bom"):
        parts = row["refs"].split()
        check(len(parts) == int(row["count"]), "BOM quantity " + row["mpn"])
        refs.extend(parts)
    check(
        len(refs) == len(set(refs)) == 218 and set(refs) == set(placed),
        "BOM vs placement",
    )
    pins = table("pins")
    nets = {(r["ref"], r["number"]): r["net"] for r in pins}
    check(set(r["ref"] for r in pins) == set(placed), "Netlist vs placement")
    print("BOM / placement:", len(refs), "parts,", len(pins), "pins")
    check(len(pins) == len(nets) == 917, "Unexpected or duplicate pin numbers")

    def same(net, *contacts):
        for contact in contacts:
            check(nets[tuple(contact.split("."))] == net, f"{contact} expected {net}")

    same("PC_VBUS", "USB6.A4", "USB6.A9", "USB6.B4", "USB6.B9", "U307.5", "U311.3")
    same("SYS_5V", "U307.6", "U1.3", "U303.3", "U304.3", "U305.3", "U306.3", "U310.3")
    same("G2_USB0_DP", "U901.72", "USB6.A6", "USB6.B6")
    same("G2_USB0_DM", "U901.71", "USB6.A7", "USB6.B7")
    same("G2_USB1_DP", "U901.74", "U951.13")
    same("G2_USB1_DM", "U901.73", "U951.12")
    same("EMMC_CLK_SOC", "U901.37", "R901.1")
    same("EMMC_CLK", "R901.2", "U902.M6")
    same("EMMC_CMD", "U901.38", "U902.M5")
    for i, (pin, ball) in enumerate(zip((36, 35, 41, 40), ("A3", "A4", "A5", "B2"))):
        same("EMMC_D" + str(i), f"U901.{pin}", f"U902.{ball}", f"R{903 + i}.2")
    for i in range(4, 8):
        net = f"EMMC_D{i}_NU"
        same(net, f"U902.B{i - 1}")
        check(not any(k[0] == "U901" and n == net for k, n in nets.items()), net)
    for i, (pin, lane) in enumerate(((2, "D0"), (5, "D1"), (8, "CLK"))):
        same("DSI_" + lane + "_P", f"J801.{pin}", f"U901.{82 - 2 * i}")
        same("DSI_" + lane + "_N", f"J801.{pin + 1}", f"U901.{81 - 2 * i}")
    same("G2_TP_INT", "U901.3", "J801.20")
    same("G2_TP_SDA", "U901.2", "J801.21")
    same("G2_TP_SCL", "U901.1", "J801.22")
    same("G2_TP_RST_N", "U901.4", "J801.23")
    same("LCD_IOVCC_1V8", "J801.18", "J801.19")
    same("LCD_VCC_3V3", "J801.38", "J801.39")
    same("AUDIO_LRCK", "U901.45", "MIC1001.3", "U1001.14")
    same("AUDIO_BCLK", "U901.46", "MIC1001.1", "U1001.16")
    print("Logical interfaces: 5 V, USB0/1, eMMC x4, DSI, touch, audio OK")

    dim = load("geometry.json")
    for ref, xy in dim["locations_mm"].items():
        r = placed[ref]
        delta = max(
            abs(float(r["x_mm"]) - xy["x"]), abs(60 - float(r["y_mm"]) - xy["y"])
        )
        check(delta < 0.002, "Check enclosure cutout " + ref)
    mic = placed["MIC1001"]
    hole = next(r for r in table("holes") if r["ref"] == "MIC1001")
    mx, my = dim["mic_hole_mm"]
    check(abs(float(mic["x_mm"]) + float(hole["dx_mm"]) - mx) < 0.002, "Mic X")
    check(abs(60 - float(mic["y_mm"]) - float(hole["dy_mm"]) - my) < 0.002, "Mic Y")
    print("Board / CAD datum check OK, including microphone port")


def mechanical():
    checks = load("check/print_meshes.json")
    check(len(checks) == 8, "Mesh count")
    for part, result in checks.items():
        for flag in ["valid_brep", "single_solid", "watertight", "consistent_normals"]:
            check(result[flag], part + " " + flag)
        for kind in ("STL", "STEP"):
            check((MECH / kind / (part + "." + kind.lower())).is_file(), part)
    check(not load("check/fit.json")["failed"], "CAD collision report")
    for plate, count in (("Gauge", 1), ("Desk_1_Frame", 2), ("Desk_2_Pod_and_feet", 7)):
        with ZipFile(MECH / "3MF" / (plate + ".3mf")) as z:
            check(z.testzip() is None, plate)
            model = ET.fromstring(z.read("3D/3dmodel.model"))
            check(model.get("unit") == "millimeter", plate)
            check(len(model.findall(".//{*}item")) == count, plate)
    print(
        "Saved mesh reports + 3MF contents OK. Rebuild CAD for fresh geometry checks."
    )


if __name__ == "__main__":
    hardware()
    mechanical()

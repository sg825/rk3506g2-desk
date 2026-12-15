"""Compare two local RK3506G2 EasyEDA Pro archives without extracting files.

    python compare.py original.epro2 public.epro2

Checks the current design after resolving updates, deleted records and document
references. All paths are supplied by the caller. No original project is bundled.
Only use trusted project archives. The script does not run native ERC or DRC,
certify importability, verify graphical equivalence, or audit private metadata.
"""

from collections import Counter, defaultdict
from pathlib import Path
import argparse
import hashlib
import json
import sys
import zipfile


def need(value, message):
    if not value:
        raise ValueError(message)


def read_project(path):
    """Resolve event records in file order. Deletion markers remove older state."""
    docs = {}
    with zipfile.ZipFile(path) as archive:
        need(archive.testzip() is None, "Archive CRC")
        need(archive.namelist().count("project2.json") == 1, "project2.json")
        meta = json.loads(archive.read("project2.json"))
        need(meta.get("title"), "Missing project title")
        files = [n for n in archive.namelist() if n.lower().endswith(".epru")]
        need(len(files) == 1, "Expected one native database")
        group = None
        for line in archive.read(files[0]).decode("utf-8-sig").splitlines():
            if not line.strip():
                continue
            left, right = line.split("||", 1)
            header = json.loads(left)
            record = json.loads(right.removesuffix("|") or "null")
            kind = header["type"]
            if kind == "DOCHEAD":
                key = (record["docType"], record["uuid"])
                group = docs.setdefault(key, defaultdict(dict))
            else:
                index = header.get("id")
                if record is None:
                    group[kind].pop(index, None)
                else:
                    group[kind][index] = record
    return docs


def only(records):
    (key,) = records
    return key


def attrs(group):
    result = defaultdict(dict)
    for row in group["ATTR"].values():
        key, value, parent = (row["key"], row["value"], row["parentId"])
        need(
            key not in result[parent] or result[parent][key] == value,
            "Conflicting attribute " + key,
        )
        result[parent][key] = value
    return result


def packed(obj):
    """Canonical form for unordered comparisons without changing precision."""

    def freeze(s):
        if isinstance(s, dict):
            return {k: freeze(s[k]) for k in sorted(s)}
        if isinstance(s, (list, tuple)):
            return [freeze(x) for x in s]
        if isinstance(s, float) and s.is_integer():
            return int(s)
        return s

    return json.dumps(
        freeze(obj), ensure_ascii=False, separators=(",", ":"), allow_nan=False
    )


def digest(obj):
    return hashlib.sha256(packed(obj).encode()).hexdigest()


def subset(obj, names):
    return tuple((obj.get(key) for key in names.split()))


def pin_xy(inst, pin):
    """Project the symbol pin into sheet coordinates with Y positive down."""
    x, y = (pin["x"], pin["y"])
    need(inst["rotation"] % 90 == 0, "Non-orthogonal schematic")
    if inst["isMirror"]:
        x = -x
    for _ in range(inst["rotation"] % 360 // 90):
        x, y = (y, -x)
    return (x + inst["x"], y + inst["y"])


def collect(path):
    """Compare by designator, net and geometry, independent of document IDs."""
    docs = read_project(path)

    def ids(t):
        return [k for kind, k in docs if kind == t]

    def get(t, k):
        need((t, k) in docs, "Missing " + t + " link")
        return docs[t, k]

    def meta(g):
        return g["META"]["META"]

    facts = defaultdict(Counter)

    def add(label, *fields):
        facts[label][packed(fields)] += 1

    board = only(ids("BOARD"))
    sch_id = only(ids("SCH"))
    pcb = get("PCB", only(ids("PCB")))
    need(meta(get("SCH", sch_id))["board"] == board == meta(pcb)["board"], "Board link")
    refs = {}
    used = defaultdict(set)
    expected = {}
    by_uid = {}
    # Each electrical pin must resolve to one named wire or an explicit NC.
    for page_id in ids("SCH_PAGE"):
        page = get("SCH_PAGE", page_id)
        props = attrs(page)
        pmeta = meta(page)
        need(pmeta["schematic"] == sch_id, "Page parent")
        n = pmeta["zIndex"]
        add("pages", n)
        points = defaultdict(set)
        wire_nets = {}
        for wire in page["WIRE"]:
            net = props[wire]["NET"]
            need(net, f"Missing wire net on page {n}")
            wire_nets[wire] = net
            add("wire_groups", n, net)
        for line in page["LINE"].values():
            net = wire_nets[line["lineGroup"]]
            endpoints = sorted(
                [subset(line, side + "X " + side + "Y") for side in ("start", "end")]
            )
            for xy in endpoints:
                points[xy].add(net)
            add("schematic_lines", n, net, endpoints)
        local_nc = {
            parent for parent, p in props.items() if p.get("NO_CONNECT") == "yes"
        }
        for inst, c in page["COMPONENT"].items():
            a = props[inst]
            ref = a["Designator"]
            need(ref and ref not in refs, "Duplicate schematic designator " + str(ref))
            refs[ref] = a
            need(
                a.get("Unique ID") and a["Unique ID"] not in by_uid,
                "Schematic Unique ID " + ref,
            )
            by_uid[a["Unique ID"]] = ref
            symbol = get("SYMBOL", a["Symbol"])
            device = meta(get("DEVICE", a["Device"]))["attributes"]
            get("FOOTPRINT", a["Footprint"])
            for t in ("Symbol", "Footprint", "Device"):
                used[t.upper()].add(a[t])
            need(
                a["Symbol"] == device["Symbol"]
                and a["Footprint"] == device["Footprint"],
                "DEVICE links " + ref,
            )
            need(c["partId"] in symbol["PART"], "PART link " + ref)
            add("schematic_components", ref, n, subset(c, "x y rotation isMirror"))
            add(
                "bom",
                ref,
                a.get("Manufacturer Part"),
                a.get("Value"),
                a.get("DNP", "no"),
                a.get("Add into BOM"),
                a.get("Convert to PCB"),
            )
            add(
                "catalog",
                ref,
                a.get("Manufacturer"),
                a.get("Supplier Part"),
                a.get("Supplier Footprint"),
            )
            pin_attrs = attrs(symbol)
            for pid, p in symbol["PIN"].items():
                need(p["partId"] == c["partId"], "PIN link " + ref)
                fields = pin_attrs[pid]
                num = fields["Pin Number"]
                name = fields.get("Pin Name")
                xy = pin_xy(c, p)
                nc = inst + "-" + pid
                options = points.get(xy, set())
                if nc in local_nc:
                    local_nc.remove(nc)
                    need(not options, f"Wire conflicts with NC at {ref}.{num}")
                    net = ""
                else:
                    need(
                        len(options) == 1,
                        f"Expected one named wire endpoint at {ref}.{num} {xy}, got {options}",
                    )
                    net = only(options)
                need(
                    (ref, num) not in expected,
                    "Duplicate logical pin " + ref + "." + num,
                )
                expected[ref, num] = net
                add("pin_locations", ref, num, xy)
                add("pin_names", ref, num, name)
                add("schematic_pin_nets", ref, num, net)
        need(not local_nc, f"Unresolved NO_CONNECT references on page {n}")
    props = attrs(pcb)
    by_id = {}
    for comp_id in pcb["COMPONENT"]:
        ref = props[comp_id]["Designator"]
        need(ref not in by_id.values(), "Duplicate PCB designator " + ref)
        by_id[comp_id] = ref
    need(set(by_id.values()) == set(refs), "Schematic and PCB reference sets differ")
    # PAD_NET keys contain an encoded tuple, unlike ordinary primitive IDs.
    padlinks = {}
    for key, v in pcb["PAD_NET"].items():
        typ, comp, num, pid = json.loads(key)
        need(typ == "PAD_NET" and comp in by_id, "PAD_NET parent")
        ref = by_id[comp]
        net = v["padNet"] or ""
        need((comp, pid) not in padlinks, "Duplicate pad link " + ref)
        need(
            num == ""
            and net == ""
            or ((ref, num) in expected and expected[ref, num] == net),
            f"PCB net mismatch {ref}.{num}",
        )
        padlinks[comp, pid] = (num, net)
    # Teardrops reference a track, via, or concatenated component and pad IDs.
    anchor = {}

    def register(k, *obj):
        need(k not in anchor, "Ambiguous routing anchor")
        anchor[k] = digest(obj)

    present = set()
    for comp, c in pcb["COMPONENT"].items():
        ref = by_id[comp]
        a = props[comp]
        sch = refs[ref]
        need(
            by_uid.get(c["attrs"].get("Unique ID")) == ref,
            "Schematic/PCB Unique ID mismatch " + ref,
        )
        need(
            a["Device"] == sch["Device"] and a["Footprint"] == sch["Footprint"],
            "PCB library links " + ref,
        )
        fp = get("FOOTPRINT", a["Footprint"])
        add("placements", ref, subset(c, "x y angle layerId"))
        for pid, p in fp["PAD"].items():
            need(
                (comp, pid) in padlinks,
                "No PAD_NET entry for physical pad " + ref + "." + p["num"],
            )
            num, net = padlinks.pop((comp, pid))
            need(num == p["num"], "Pad pin mismatch " + ref + "." + num)
            if num:
                present.add((ref, num))
            add("pad_nets", ref, num, net)
            add(
                "pad_positions",
                ref,
                num,
                net,
                subset(p, "layerId centerX centerY padAngle plated"),
            )
            add("pad_shapes", ref, num, subset(p, "defaultPad specialPad"))
            add(
                "pad_drills",
                ref,
                num,
                subset(p, "hole relativeAngle padOffsetX padOffsetY"),
            )
            add("mask", ref, num, subset(p, "topSolderExpansion bottomSolderExpansion"))
            add("paste", ref, num, subset(p, "topPasteExpansion bottomPasteExpansion"))
            register(comp + pid, "PAD", ref, num, p["centerX"], p["centerY"])
        for q in fp["FILL"].values():
            if q["layerId"] == 12:
                add("mechanical_holes", ref, q["path"])
            elif q["layerId"] in (1, 2, 15, 16):
                add("library_copper", ref, q["layerId"], q["path"])
            elif q["layerId"] in (7, 8):
                add("paste_apertures", ref, q["layerId"], q["path"])
    # The original U902 has 20 unconnected NC/RFU records without copper lands.
    for (comp, pid), (num, net) in padlinks.items():
        ref = by_id[comp]
        need(
            ref == "U902" and (not net) and ((ref, num) not in present),
            "Unexpected orphan PAD_NET " + ref + "." + num,
        )
        add("stale_nc", ref, num)
    for (ref, num), net in expected.items():
        if (ref, num) not in present:
            need(
                ref == "U902" and (not net),
                "Connected pin lacking pad " + ref + "." + num,
            )
            add("missing_nc_lands", ref, num)
    for k, v in pcb["NET"].items():
        _, name = json.loads(k)
        if name:
            add("net_names", name)
            add(
                "differential",
                name,
                subset(v, "differentialName isPositiveNet equalLengthGroupName"),
            )
    for k, v in pcb["LAYER"].items():
        if v["use"]:
            add("active_layers", json.loads(k)[1], v["layerId"], v["layerType"])
    for k, v in pcb["LAYER_PHYS"].items():
        add(
            "stackup",
            json.loads(k)[1],
            subset(v, "zIndex thickness permittivity lossTangent"),
        )
    geometry = {
        "LINE": "netName layerId startX startY endX endY width",
        "VIA": "netName centerX centerY holeDiameter viaDiameter viaType unusedInnerLayers",
        "POLY": "netName layerId path width polyType",
        "FILL": "netName layerId path width fillStyle isBridgingCopper networkList",
        "POUR": "netName layerId path width order pourType keepIsland",
        "REGION": "layerId path width prohibitType regionType",
        "ARC": "netName layerId startX startY endX endY width angle",
        "HOLE": "centerX centerY width height angle",
    }
    for typ, fields in geometry.items():
        for key, v in pcb[typ].items():
            content = subset(v, fields)
            add(typ, content)
            register(key, typ, content)
    for key, v in pcb["POURED"].items():
        src = json.loads(key)[1]
        need(src in pcb["POUR"], "POURED cache has no POUR")
        add(
            "saved_copper",
            anchor[src],
            digest(
                [
                    {k: val for k, val in part.items() if k != "id"}
                    for part in v["pourFill"]
                ]
            ),
        )
    for v in pcb["TEARDROP"].values():
        need(all((item in anchor for item in v["refs"])), "Dangling TEARDROP reference")
        add("teardrop", subset(v, "netName layerId path"))
        add("teardrop_links", digest(v["path"]), sorted((anchor[k] for k in v["refs"])))
    unused = {t: len(set(ids(t)) - used[t]) for t in ("DEVICE", "SYMBOL", "FOOTPRINT")}
    info = {
        "library_usage": {t: len(labels) for t, labels in used.items()},
        "unused": unused,
        "non_design_docs": sorted(
            set((kind for kind, uuid in docs))
            - {"BOARD", "SCH", "SCH_PAGE", "PCB", "DEVICE", "FOOTPRINT", "SYMBOL"}
        ),
    }
    return (facts, info)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="Original native archive")
    parser.add_argument("candidate", type=Path, help="Native copy to compare")
    args = parser.parse_args()
    try:
        old, before = collect(args.source)
        new, after = collect(args.candidate)
    except (OSError, ValueError, KeyError, TypeError, zipfile.BadZipFile) as exc:
        parser.error(f"Cannot resolve project records: {exc}")

    print("Original", before)
    print("Copy", after)
    changed = []
    for label in sorted(old.keys() | new.keys()):
        a, b = old[label], new[label]
        if a == b:
            print(" MATCH", label, sum(a.values()))
            continue
        changed.append(label)
        removed, added = a - b, b - a
        print(f" DIFF {label} -{sum(removed.values())} +{sum(added.values())}")
        for prefix, diff in [("-", removed), ("+", added)]:
            for line, count in list(diff.items())[:2]:
                print(f"   {prefix} {count}x {line[:200]}")
    if changed:
        print("Mismatch:", ", ".join(changed))
        return 1
    print("Compared design records match. This does not replace native ERC or DRC.")
    return 0


if __name__ == "__main__":
    sys.exit(main())

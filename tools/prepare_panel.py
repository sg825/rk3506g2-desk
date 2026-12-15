"""Convert locally obtained HD62002C40-V1 panel and touch data. No network I/O."""

import argparse
import re
from pathlib import Path

RECORD = re.compile(
    r"\{\s*(0x[0-9a-fA-F]{1,2}|REGFLAG_DELAY)\s*,\s*(\d+)\s*,"
    r"\s*\{([^{}]*)\}\s*\}"
)
DEFAULT_ROOT = Path(__file__).resolve().parents[1] / "local" / "panel"


def octets(text):
    if not text.strip():
        return []
    fields = re.split(r"[\s,]+", text.strip(" \n\t\r,"))
    if not all(re.fullmatch(r"0x[\da-fA-F]{1,2}", x) for x in fields):
        raise ValueError("Expected comma-separated hex bytes")
    return [int(x, 16) for x in fields]


def lcd(text):
    text = re.sub(r"//[^\n]*|/\*.*?\*/", "", text, flags=re.S)
    records = RECORD.findall(text)
    if len(records) != 41 or text.count("{") not in (82, 83):
        raise ValueError(
            "Unexpected panel table, expected 41 records including delay rows"
        )
    packets = []
    for cmd, length, data in records:
        count = int(length)
        if cmd == "REGFLAG_DELAY":
            if not packets or not 0 <= packets[-1][1] + count <= 255:
                raise ValueError("Invalid delay")
            packets[-1][1] += count
            continue
        params = octets(data)
        if count == 0 and params == [0]:
            params.clear()
        if len(params) != count or count > 254:
            raise ValueError("Invalid command length")
        kind = (0x05, 0x15, 0x39)[min(count, 2)]
        packets.append([kind, 0, count + 1, int(cmd, 16), *params])
    if packets[-2:] != [[5, 120, 1, 0x11], [5, 20, 1, 0x29]]:
        raise ValueError("Check sleep-out / display-on order and delays")
    body = "".join("    " + bytes(row).hex(" ") + "\n" for row in packets)
    return "panel-init-sequence = [\n" + body + "];\n", len(packets)


def touch(text):
    data = bytes(octets(text))
    if len(data) != 186 or sum(data[:-1]) % 256 or data[-1] != 1:
        raise ValueError("GT911 length, checksum or refresh flag invalid")
    dims = (int.from_bytes(data[1:3], "little"), int.from_bytes(data[3:5], "little"))
    if dims != (360, 960):
        raise ValueError("Expected touch resolution 360 x 960")
    return data


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--normal", type=Path, required=True, help="forward-scan table")
    p.add_argument("--reverse", type=Path, help="optional reverse-scan table")
    p.add_argument("--touch", type=Path, required=True, help="GT911 hex .cfg file")
    p.add_argument("--out", type=Path, default=DEFAULT_ROOT)
    args = p.parse_args()
    # Validate all inputs before creating any output files.
    cfg = touch(args.touch.read_text(encoding="utf-8-sig"))
    dtsi = {}
    for name in ("normal", "reverse"):
        source = getattr(args, name)
        if source:
            data, n = lcd(source.read_text(encoding="utf-8-sig"))
            dtsi[args.out / f"hd62002c40-v1-init-{name}.dtsi"] = data
            print(name, n, "DSI packets")
    out = args.out / "firmware/hw-orb/goodix/hd62002c40-v1.bin"
    out.parent.mkdir(parents=True, exist_ok=True)
    for path, data in dtsi.items():
        path.write_bytes(data.encode("ascii"))
    out.write_bytes(cfg)
    print("GT911", len(cfg), "bytes, 360 x 960, checksum OK")


if __name__ == "__main__":
    main()

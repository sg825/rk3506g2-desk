"""Generate private LVGL font source from fonts selected by the builder."""

import argparse
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont

parser = argparse.ArgumentParser()
parser.add_argument("--ui", required=True, help="CJK font")
parser.add_argument("--number", help="font for large numbers")
parser.add_argument("--mono", help="monospaced ASCII font")
parser.add_argument("--output", required=True, type=Path)
parser.add_argument(
    "--full", action="store_true", help="add basic CJK and GB2312 symbols"
)
args = parser.parse_args()
base = Path(__file__).resolve().parent
source = "".join(
    p.read_text(encoding="utf-8")
    for p in sorted(base.iterdir())
    if p.suffix in (".c", ".h")
)
characters = sorted(
    set(range(32, 127)) | {ord(c) for c in source if 127 < ord(c) < 65536}
)
radio_characters = set(characters)
if args.full:
    radio_characters.update(range(0x4E00, 0xA000))
    for high in list(range(0xA1, 0xAA)) + list(range(0xB0, 0xF8)):
        for low in range(0xA1, 0xFF):
            try:
                radio_characters.add(ord(bytes([high, low]).decode("gb2312")))
            except UnicodeDecodeError:
                pass
parts = ['#include "lvgl.h"\n']


def font_data(name, path, size, codepoints):
    font = ImageFont.truetype(path, size, index=0)
    asc, desc = font.getmetrics()
    bitmap = bytearray()
    glyphs = ["{0}"]
    for cp in codepoints:
        ch = chr(cp)
        left, top, right, bottom = font.getbbox(ch, anchor="ls")
        width, height = right - left, bottom - top
        index = len(bitmap)
        if width and height:
            image = Image.new("L", (width, height))
            ImageDraw.Draw(image).text(
                (-left, -top), ch, font=font, fill=255, anchor="ls"
            )
            q = [min(15, (v + 8) // 17) for v in image.tobytes()]
            if len(q) % 2:
                q.append(0)
            bitmap.extend((q[i] << 4) | q[i + 1] for i in range(0, len(q), 2))
        advance = round(font.getlength(ch) * 16)
        glyphs.append(
            f"{{.bitmap_index={index},.adv_w={advance},.box_w={width},.box_h={height},.ofs_x={left},.ofs_y={-bottom}}}"
        )
    parts.append(f"static const uint8_t {name}_bitmap[] = {{\n")
    for i in range(0, len(bitmap), 20):
        parts.append(",".join(f"0x{x:02x}" for x in bitmap[i : i + 20]) + ",\n")
    parts.append("};\n")
    parts.append(
        f"static const lv_font_fmt_txt_glyph_dsc_t {name}_glyphs[] = {{\n"
        + ",\n".join(glyphs)
        + "\n};\n"
    )
    start = min(codepoints)
    parts.append(
        f"static const uint16_t {name}_unicode[] = {{"
        + ",".join(str(cp - start) for cp in codepoints)
        + "};\n"
    )
    parts.append(f"""static const lv_font_fmt_txt_cmap_t {name}_cmaps[] = {{
        {{.range_start={start},.range_length={max(codepoints) - start + 1},.glyph_id_start=1,
         .unicode_list={name}_unicode,.glyph_id_ofs_list=NULL,.list_length={len(codepoints)},.type=LV_FONT_FMT_TXT_CMAP_SPARSE_TINY}}
    }};
    static lv_font_fmt_txt_dsc_t {name}_dsc = {{
        .glyph_bitmap={name}_bitmap,.glyph_dsc={name}_glyphs,.cmaps={name}_cmaps,
        .kern_dsc=NULL,.kern_scale=0,.cmap_num=1,.bpp=4,.kern_classes=0,.bitmap_format=0
    }};
    const lv_font_t {name} = {{
        .get_glyph_dsc=lv_font_get_glyph_dsc_fmt_txt,.get_glyph_bitmap=lv_font_get_bitmap_fmt_txt,
        .line_height={asc + desc},.base_line={desc},.subpx=LV_FONT_SUBPX_NONE,
        .underline_position=-1,.underline_thickness=1,.dsc=&{name}_dsc{",.fallback=&orb_font16" if size in (20, 26) else ""}
    }};
    """)
    print(name, len(codepoints), "glyphs;", len(bitmap), "bitmap bytes")


for size in [16, 20, 26]:
    font_data(
        f"orb_font{size}",
        args.ui,
        size,
        sorted(radio_characters) if size in (16, 26) else characters,
    )
for name, size, symbols in [
    ("clock72", 72, " 0123456789:-"),
    ("flip112", 112, " 0123456789-"),
    ("number48", 48, " 0123456789-+.%:/"),
]:
    font_data(
        "orb_" + name, args.number or args.ui, size, sorted(set(map(ord, symbols)))
    )
font_data("orb_mono16", args.mono or args.number or args.ui, 16, list(range(32, 127)))
args.output.write_text("".join(parts), encoding="utf-8")

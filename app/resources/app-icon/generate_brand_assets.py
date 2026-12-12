"""Authoring-only brand pipeline. Runtime and CMake never invoke this script.

Requires an already-installed Pillow. Generate into staging, validate the complete
set, then atomically replace each artifact with rollback on failure. ``--check``
is read-only and validates the checked-in generation against brand-assets.json.
"""

from __future__ import annotations

import argparse
import hashlib
import io
import json
import math
import os
from pathlib import Path
import shutil
import struct
import tempfile

import PIL
from PIL import Image, ImageDraw


SIZES = (16, 24, 32, 48, 64, 128, 256)
CANONICAL_ALPHA_CUTOFF = 3
GOLD_DARK = (119, 75, 28, 255)
GOLD = (220, 169, 72, 255)
GOLD_LIGHT = (255, 222, 139, 255)
BLUE_DARK = (19, 73, 111, 255)
BLUE = (37, 157, 205, 255)
BLUE_LIGHT = (163, 235, 244, 255)

# Single geometry source for both the simplified PNG and SVG. Changing a ring,
# orbit, pointer, or jewel here changes both outputs in the same generation.
HALO = {
    "outer": (112, 112, 912, 912),
    "outer_inner": (122, 122, 902, 902),
    "outer_arc": (132, 132, 892, 892),
    "orbit": (80, 354, 944, 670),
    "orbit_inner": (86, 360, 938, 664),
    "orbit_arc": (92, 366, 932, 658),
    "pointer_dark": (391, 637, 676, 343),
    "pointer_light": (402, 626, 671, 349),
    "pointer_head_dark": ((704, 310), (674, 402), (624, 351)),
    "pointer_head_light": ((687, 337), (671, 379), (646, 354)),
    "counterweight": ((365, 666), (401, 592), (426, 640)),
    "jewel_outer": (428, 428, 596, 596),
    "jewel_gold": (440, 440, 584, 584),
    "jewel_dark": (452, 452, 572, 572),
    "jewel_blue": (461, 461, 563, 563),
    "jewel_facet": ((478, 474), (527, 461), (552, 505), (499, 537), (465, 516)),
    "jewel_glint": (477, 475, 510, 508),
}

ARTIFACT_NAMES = [
    "astrolabe-user-master-2048.png", "astrolabe-master-2048.png", "halo-simplified.svg",
    "app.ico", "orchestrate-512.png", "app-16-simplified.png",
    "app-24-detailed.png", "app-24-simplified.png", "app-32-detailed.png", "app-32-simplified.png",
    "small-size-comparison.png",
] + [f"app-{size}.png" for size in SIZES]


def sha256(path: Path) -> str:
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def resize_premultiplied(image: Image.Image, size: int) -> Image.Image:
    # Premultiplication prevents hidden RGB in transparent pixels from forming
    # light/dark fringes during Lanczos resampling.
    return image.convert("RGBa").resize((size, size), Image.Resampling.LANCZOS).convert("RGBA")


def simplified_halo() -> Image.Image:
    scale = 1024
    image = Image.new("RGBA", (scale, scale), (0, 0, 0, 0))
    draw = ImageDraw.Draw(image)
    draw.ellipse(HALO["outer"], outline=GOLD_DARK, width=48)
    draw.ellipse(HALO["outer_inner"], outline=GOLD, width=30)
    draw.arc(HALO["outer_arc"], 202, 338, fill=GOLD_LIGHT, width=10)
    draw.arc(HALO["outer_arc"], 22, 142, fill=GOLD_LIGHT, width=6)

    orbit = Image.new("RGBA", image.size, (0, 0, 0, 0))
    orbit_draw = ImageDraw.Draw(orbit)
    orbit_draw.ellipse(HALO["orbit"], outline=GOLD_DARK, width=38)
    orbit_draw.ellipse(HALO["orbit_inner"], outline=GOLD, width=22)
    orbit_draw.arc(HALO["orbit_arc"], 190, 320, fill=GOLD_LIGHT, width=7)
    orbit = orbit.rotate(-24, Image.Resampling.BICUBIC, center=(512, 512))
    image.alpha_composite(orbit)
    draw = ImageDraw.Draw(image)
    draw.line(HALO["pointer_dark"], fill=GOLD_DARK, width=42)
    draw.line(HALO["pointer_light"], fill=GOLD_LIGHT, width=18)
    draw.polygon(HALO["pointer_head_dark"], fill=GOLD_DARK)
    draw.polygon(HALO["pointer_head_light"], fill=GOLD_LIGHT)
    draw.polygon(HALO["counterweight"], fill=GOLD)
    draw.ellipse(HALO["jewel_outer"], fill=GOLD_DARK)
    draw.ellipse(HALO["jewel_gold"], fill=GOLD_LIGHT)
    draw.ellipse(HALO["jewel_dark"], fill=BLUE_DARK)
    draw.ellipse(HALO["jewel_blue"], fill=BLUE)
    draw.polygon(HALO["jewel_facet"], fill=(56, 181, 218, 255))
    draw.ellipse(HALO["jewel_glint"], fill=BLUE_LIGHT)
    return image


def color_hex(color: tuple[int, int, int, int]) -> str:
    return "#{:02x}{:02x}{:02x}".format(*color[:3])


def ellipse_xml(box: tuple[int, int, int, int], color: tuple[int, int, int, int], width: int) -> str:
    x1, y1, x2, y2 = box
    return (f'<ellipse cx="{(x1 + x2) / 2:g}" cy="{(y1 + y2) / 2:g}" '
            f'rx="{(x2 - x1) / 2:g}" ry="{(y2 - y1) / 2:g}" fill="none" '
            f'stroke="{color_hex(color)}" stroke-width="{width}"/>')


def circle_xml(box: tuple[int, int, int, int], color: tuple[int, int, int, int]) -> str:
    x1, y1, x2, y2 = box
    return (f'<circle cx="{(x1 + x2) / 2:g}" cy="{(y1 + y2) / 2:g}" '
            f'r="{(x2 - x1) / 2:g}" fill="{color_hex(color)}"/>')


def arc_xml(box: tuple[int, int, int, int], start: float, end: float,
            color: tuple[int, int, int, int], width: int) -> str:
    x1, y1, x2, y2 = box
    cx, cy = (x1 + x2) / 2, (y1 + y2) / 2
    rx, ry = (x2 - x1) / 2, (y2 - y1) / 2

    def point(angle: float) -> tuple[float, float]:
        radians = math.radians(angle)
        return cx + rx * math.cos(radians), cy + ry * math.sin(radians)

    first = point(start)
    last = point(end)
    large = 1 if (end - start) % 360 > 180 else 0
    return (f'<path d="M{first[0]:g} {first[1]:g} A{rx:g} {ry:g} 0 {large} 1 '
            f'{last[0]:g} {last[1]:g}" fill="none" stroke="{color_hex(color)}" '
            f'stroke-width="{width}" stroke-linecap="round"/>')


def line_xml(points: tuple[int, int, int, int], color: tuple[int, int, int, int], width: int) -> str:
    x1, y1, x2, y2 = points
    return (f'<path d="M{x1} {y1} L{x2} {y2}" stroke="{color_hex(color)}" '
            f'stroke-width="{width}" stroke-linecap="round"/>')


def polygon_xml(points: tuple[tuple[int, int], ...], color: tuple[int, int, int, int]) -> str:
    data = " ".join(f"{x},{y}" for x, y in points)
    return f'<polygon points="{data}" fill="{color_hex(color)}"/>'


def simplified_svg() -> str:
    # SVG and Pillow use the exact same HALO paths, dimensions, and flat colors.
    parts = [
        '<svg xmlns="http://www.w3.org/2000/svg" width="1024" height="1024" viewBox="0 0 1024 1024">',
        '  <!-- Generated from HALO in generate_brand_assets.py; do not fork geometry. -->',
        "  " + ellipse_xml(HALO["outer"], GOLD_DARK, 48),
        "  " + ellipse_xml(HALO["outer_inner"], GOLD, 30),
        "  " + arc_xml(HALO["outer_arc"], 202, 338, GOLD_LIGHT, 10),
        "  " + arc_xml(HALO["outer_arc"], 22, 142, GOLD_LIGHT, 6),
        '  <g transform="rotate(-24 512 512)">',
        "    " + ellipse_xml(HALO["orbit"], GOLD_DARK, 38),
        "    " + ellipse_xml(HALO["orbit_inner"], GOLD, 22),
        "    " + arc_xml(HALO["orbit_arc"], 190, 320, GOLD_LIGHT, 7),
        "  </g>",
        "  " + line_xml(HALO["pointer_dark"], GOLD_DARK, 42),
        "  " + line_xml(HALO["pointer_light"], GOLD_LIGHT, 18),
        "  " + polygon_xml(HALO["pointer_head_dark"], GOLD_DARK),
        "  " + polygon_xml(HALO["pointer_head_light"], GOLD_LIGHT),
        "  " + polygon_xml(HALO["counterweight"], GOLD),
        "  " + circle_xml(HALO["jewel_outer"], GOLD_DARK),
        "  " + circle_xml(HALO["jewel_gold"], GOLD_LIGHT),
        "  " + circle_xml(HALO["jewel_dark"], BLUE_DARK),
        "  " + circle_xml(HALO["jewel_blue"], BLUE),
        "  " + polygon_xml(HALO["jewel_facet"], BLUE),
        "  " + circle_xml(HALO["jewel_glint"], BLUE_LIGHT),
        "</svg>",
        "",
    ]
    return "\n".join(parts)


def png_bytes(image: Image.Image) -> bytes:
    output = io.BytesIO()
    image.save(output, "PNG", optimize=True)
    return output.getvalue()


def write_ico(path: Path, images: list[tuple[int, Image.Image]]) -> None:
    payloads = [(size, png_bytes(image)) for size, image in images]
    header = struct.pack("<HHH", 0, 1, len(payloads))
    offset = 6 + 16 * len(payloads)
    entries = bytearray()
    body = bytearray()
    for size, payload in payloads:
        entries.extend(struct.pack(
            "<BBBBHHII", size % 256, size % 256, 0, 0, 1, 32, len(payload), offset,
        ))
        body.extend(payload)
        offset += len(payload)
    path.write_bytes(header + entries + body)


def generate(source: Path, output: Path) -> None:
    with Image.open(source) as opened:
        opened.load()
        if opened.format != "PNG" or opened.size != (2048, 2048) or opened.mode != "RGBA":
            raise SystemExit(f"Expected a 2048x2048 RGBA PNG, got {opened.format} {opened.size} {opened.mode}")
        source_image = opened.copy()
    alpha = source_image.getchannel("A")
    if alpha.getextrema() != (0, 255):
        raise SystemExit(f"Expected effective alpha with both transparent and opaque pixels, got {alpha.getextrema()}")
    corners = [(0, 0), (2047, 0), (0, 2047), (2047, 2047)]
    raw_corner_alpha = [source_image.getpixel(point)[3] for point in corners]
    if any(value > 16 for value in raw_corner_alpha):
        raise SystemExit(f"Mother-image corners are not effectively transparent: {raw_corner_alpha}")

    raw_path = output / "astrolabe-user-master-2048.png"
    shutil.copyfile(source, raw_path)
    master = source_image.copy()
    master.putalpha(master.getchannel("A").point(
        lambda value: 0 if value <= CANONICAL_ALPHA_CUTOFF else value
    ))
    master_path = output / "astrolabe-master-2048.png"
    master.save(master_path, "PNG", optimize=True)
    canonical_corner_alpha = [master.getpixel(point)[3] for point in corners]
    if canonical_corner_alpha != [0, 0, 0, 0]:
        raise SystemExit(f"Canonical master corners are not transparent: {canonical_corner_alpha}")

    detailed = {size: resize_premultiplied(master, size) for size in (*SIZES, 512)}
    halo = simplified_halo()
    simplified = {size: resize_premultiplied(halo, size) for size in (16, 24, 32)}
    (output / "halo-simplified.svg").write_text(simplified_svg(), encoding="utf-8")
    for size in SIZES:
        # Working choice only. Windows visual acceptance must select 24/32 later.
        selected = simplified[16] if size == 16 else detailed[size]
        selected.save(output / f"app-{size}.png", "PNG", optimize=True)
    detailed[512].save(output / "orchestrate-512.png", "PNG", optimize=True)
    simplified[16].save(output / "app-16-simplified.png", "PNG", optimize=True)
    for size in (24, 32):
        detailed[size].save(output / f"app-{size}-detailed.png", "PNG", optimize=True)
        simplified[size].save(output / f"app-{size}-simplified.png", "PNG", optimize=True)
    write_ico(output / "app.ico", [(size, simplified[16] if size == 16 else detailed[size]) for size in SIZES])

    sheet = Image.new("RGBA", (640, 300), (0, 0, 0, 0))
    sheet_draw = ImageDraw.Draw(sheet)
    sheet_draw.rectangle((0, 0, 319, 299), fill=(246, 243, 235, 255))
    sheet_draw.rectangle((320, 0, 639, 299), fill=(16, 24, 39, 255))
    sheet_draw.text((16, 12), "100% authoring comparison - not Windows acceptance", fill=(60, 60, 60, 255))
    for row, size in enumerate((16, 24, 32)):
        y = 70 + row * 70
        sheet_draw.text((16, y), f"{size}px detailed / simplified", fill=(60, 60, 60, 255))
        for x, variant in ((180, detailed[size]), (250, simplified[size])):
            sheet.alpha_composite(variant, (x, y))
            sheet.alpha_composite(variant, (x + 320, y))
    sheet.save(output / "small-size-comparison.png", "PNG", optimize=True)

    metadata = {
        "authoring_tool": f"Pillow {PIL.__version__}",
        "runtime_image_library_added": False,
        "source": {
            "file": raw_path.name, "sha256": sha256(raw_path),
            "format": "PNG", "size": [2048, 2048], "mode": "RGBA",
            "alpha_extrema": list(alpha.getextrema()), "corner_alpha": raw_corner_alpha,
        },
        "canonical_master": {
            "file": master_path.name, "sha256": sha256(master_path),
            "near_zero_alpha_normalized_to_zero": CANONICAL_ALPHA_CUTOFF,
            "corner_alpha": canonical_corner_alpha,
        },
        "working_selection": {"16": "simplified", "24": "detailed (pending Windows comparison)",
                              "32": "detailed (pending Windows comparison)", "48+": "detailed"},
        "files": {name: sha256(output / name) for name in ARTIFACT_NAMES},
    }
    (output / "brand-assets.json").write_text(
        json.dumps(metadata, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
    )


def validate_directory(output: Path) -> dict:
    metadata_path = output / "brand-assets.json"
    if not metadata_path.is_file():
        raise SystemExit(f"Missing brand metadata: {metadata_path}")
    try:
        metadata = json.loads(metadata_path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as error:
        raise SystemExit(f"Invalid brand metadata: {metadata_path}: {error}") from error
    files = metadata.get("files")
    if not isinstance(files, dict):
        raise SystemExit("brand-assets.json has no files hash map")
    for name in ARTIFACT_NAMES:
        path = output / name
        if not path.is_file():
            raise SystemExit(f"Missing brand artifact: {path}")
        expected = files.get(name)
        if not isinstance(expected, str) or sha256(path) != expected:
            raise SystemExit(f"Mixed-generation or modified artifact: {path}")
    for section in ("source", "canonical_master"):
        record = metadata.get(section, {})
        path = output / record.get("file", "")
        if not path.is_file() or sha256(path) != record.get("sha256"):
            raise SystemExit(f"Invalid {section} source hash: {path}")

    sizes = {"astrolabe-user-master-2048.png": 2048, "astrolabe-master-2048.png": 2048,
             "orchestrate-512.png": 512}
    for size in SIZES:
        sizes[f"app-{size}.png"] = size
    for size in (16, 24, 32):
        sizes[f"app-{size}-simplified.png"] = size
    for size in (24, 32):
        sizes[f"app-{size}-detailed.png"] = size
    for name, expected_size in sizes.items():
        with Image.open(output / name) as image:
            image.load()
            if image.format != "PNG" or image.size != (expected_size, expected_size) or image.mode != "RGBA":
                raise SystemExit(f"Invalid PNG format/size/mode: {output / name}")
            alpha_min, alpha_max = image.getchannel("A").getextrema()
            if alpha_min != 0 or alpha_max <= 0:
                raise SystemExit(f"PNG lacks effective alpha: {output / name}")
            last = expected_size - 1
            corners = [(0, 0), (last, 0), (0, last), (last, last)]
            # The raw supplied master may retain near-zero alpha noise; the
            # canonical master and every derived icon must have zero-alpha corners.
            corner_limit = 16 if name == "astrolabe-user-master-2048.png" else 0
            if any(image.getpixel(point)[3] > corner_limit for point in corners):
                raise SystemExit(f"PNG corners are not effectively transparent: {output / name}")

    with Image.open(output / "small-size-comparison.png") as comparison:
        comparison.load()
        if comparison.format != "PNG" or comparison.size != (640, 300) or comparison.mode != "RGBA":
            raise SystemExit("Invalid small-size comparison sheet")
    svg = (output / "halo-simplified.svg").read_text(encoding="utf-8")
    if "viewBox=\"0 0 1024 1024\"" not in svg or "<circle" not in svg or "<path" not in svg:
        raise SystemExit("Simplified SVG is incomplete")

    data = (output / "app.ico").read_bytes()
    if len(data) < 6:
        raise SystemExit("Invalid ICO header")
    reserved, kind, count = struct.unpack_from("<HHH", data)
    if reserved != 0 or kind != 1 or count != len(SIZES):
        raise SystemExit("Invalid ICO type or size count")
    actual_sizes = set()
    for index in range(count):
        entry = 6 + index * 16
        width, height, _, _, planes, bits, length, offset = struct.unpack_from("<BBBBHHII", data, entry)
        size = 256 if width == 0 else width
        if size != (256 if height == 0 else height) or planes != 1 or bits != 32:
            raise SystemExit("Invalid ICO entry")
        payload = data[offset:offset + length]
        with Image.open(io.BytesIO(payload)) as embedded:
            embedded.load()
            with Image.open(output / f"app-{size}.png") as working:
                if embedded.size != (size, size) or embedded.mode != "RGBA" or embedded.tobytes() != working.tobytes():
                    raise SystemExit(f"ICO entry does not match app-{size}.png")
        actual_sizes.add(size)
    if actual_sizes != set(SIZES):
        raise SystemExit(f"ICO size set mismatch: {sorted(actual_sizes)}")
    return metadata


def replace_generation(staging: Path, output: Path) -> None:
    output.mkdir(parents=True, exist_ok=True)
    backup = Path(tempfile.mkdtemp(prefix=f".{output.name}-backup-", dir=output.parent))
    replaced = []
    try:
        # Metadata is the generation manifest and is replaced last.
        for name in [*ARTIFACT_NAMES, "brand-assets.json"]:
            target = output / name
            if target.exists():
                shutil.copy2(target, backup / name)
            os.replace(staging / name, target)
            replaced.append(name)
    except Exception:
        for name in reversed(replaced):
            target = output / name
            saved = backup / name
            if saved.exists():
                os.replace(saved, target)
            else:
                target.unlink(missing_ok=True)
        raise
    finally:
        shutil.rmtree(staging, ignore_errors=True)
        shutil.rmtree(backup, ignore_errors=True)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, nargs="?", help="2048x2048 RGBA mother PNG")
    parser.add_argument("--output", type=Path, default=Path(__file__).resolve().parent)
    parser.add_argument("--check", action="store_true", help="read-only validation; never writes artifacts")
    args = parser.parse_args()
    output = args.output.resolve()
    if args.check:
        metadata = validate_directory(output)
        if args.source:
            source = args.source.resolve()
            if not source.is_file() or sha256(source) != metadata["source"]["sha256"]:
                raise SystemExit("Supplied source does not match the recorded mother image")
        print(f"Brand assets OK: {len(ARTIFACT_NAMES)} artifacts, seven-size ICO, hashes and alpha verified: {output}")
        return
    if not args.source:
        parser.error("source is required unless --check is used")
    source = args.source.resolve()
    if not source.is_file():
        raise SystemExit(f"Mother image is unavailable: {source}")
    output.parent.mkdir(parents=True, exist_ok=True)
    staging = Path(tempfile.mkdtemp(prefix=f".{output.name}-staging-", dir=output.parent))
    try:
        generate(source, staging)
        metadata = validate_directory(staging)
        replace_generation(staging, output)
    except Exception:
        shutil.rmtree(staging, ignore_errors=True)
        raise
    print(json.dumps(metadata["source"], ensure_ascii=False))
    print(json.dumps(metadata["canonical_master"], ensure_ascii=False))
    print(f"Generated and validated {len(ARTIFACT_NAMES)} brand artifacts in {output}")


if __name__ == "__main__":
    main()
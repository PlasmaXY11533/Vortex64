"""Generate transparent logo PNG and multi-resolution Windows .ico from Vortex64.png."""
from pathlib import Path
from PIL import Image


def main() -> int:
    src = Path(r"C:\Users\vadim\Downloads\Vortex64.png")
    out_dir = Path(__file__).resolve().parent.parent / "ui" / "assets"
    out_dir.mkdir(parents=True, exist_ok=True)

    im = Image.open(src).convert("RGBA")
    px = im.load()
    w, h = im.size

    # Clean up faint alpha<12 noise from background matting
    for y in range(h):
        for x in range(w):
            r, g, b, a = px[x, y]
            if a < 12:
                px[x, y] = (0, 0, 0, 0)

    # Save full transparent logo (cropped cleanly to opaque bounds)
    full_bbox = im.getchannel("A").getbbox()
    if full_bbox:
        im.crop(full_bbox).save(out_dir / "vortex64_logo.png")

    # Separate top V-emblem from bottom wordmark using the horizontal transparent gap
    alpha_px = im.getchannel("A").load()
    opaque_rows = [y for y in range(h) if any(alpha_px[x, y] > 20 for x in range(w))]
    split_y = h
    for i in range(len(opaque_rows) - 1):
        if opaque_rows[i + 1] - opaque_rows[i] > 10:
            split_y = opaque_rows[i] + 1
            break

    emblem_region = im.crop((0, 0, w, split_y))
    ebbox = emblem_region.getchannel("A").getbbox()
    emblem = emblem_region.crop(ebbox)

    ew, eh = emblem.size
    side = int(max(ew, eh) * 1.08)
    canvas = Image.new("RGBA", (side, side), (0, 0, 0, 0))
    canvas.paste(emblem, ((side - ew) // 2, (side - eh) // 2), emblem)

    ico_path = out_dir / "vortex64.ico"
    sizes = [(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)]
    canvas.save(ico_path, format="ICO", sizes=sizes)
    print(f"[OK] Emblem cropped: {ew}x{eh} -> square {side}x{side}, saved {ico_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

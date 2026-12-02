"""KiCad のプロジェクトを検査して、確認用の画像を出す。

1. 回路図の検査（ERC）
2. 基板の検査（DRC。回路図と基板が一致しているかも見る）
3. 穴あき基板なら、部品の足とビアが穴の上にあるか（check_grid.py）
4. 画像：回路図、基板の表（F）と裏（B、左右反転）、3D の表と裏

    uv run --no-project --with pymupdf --with pillow -- python -I hardware/tools/render.py hardware/proto-dev

画像と検査の報告は <プロジェクト>/render/ に出す（git には入れない）。
kicad-cli は環境変数 KICAD_CLI、なければ既定のインストール先から探す。

穴あき基板の被覆線は、面と色ごとの内層（名前が「被覆線_裏_黒」など。表 は部品面、裏 はその反対）に描いてある。
その面の図で、線を名前の色で塗り、裸の線とパッドを銅の色で塗って、凡例を付ける。
"""

import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

import pymupdf
from PIL import Image, ImageDraw, ImageFilter, ImageFont

FRONT_LAYERS = "Edge.Cuts,User.1,F.Cu,F.SilkS,F.Fab"
BACK_LAYERS = "Edge.Cuts,User.1,B.Cu,B.SilkS,B.Fab"
WIRE_COLORS = {
    "黒": (30, 30, 30), "灰": (140, 140, 140), "白": (250, 250, 250), "緑": (47, 158, 68),
    "茶": (139, 90, 43), "黄": (245, 196, 0), "赤": (214, 40, 40), "橙": (240, 140, 0),
    "紫": (123, 63, 181), "青": (31, 111, 209),
}
COPPER = (205, 127, 50)  # 裸の線とパッド（青い被覆線と見分けられる色にする）
MARGIN_PT = 8


def kicad_cli():
    candidates = [
        os.environ.get("KICAD_CLI"),
        shutil.which("kicad-cli"),
        str(Path(os.environ.get("LOCALAPPDATA", "")) / "Programs/KiCad/10.0/bin/kicad-cli.exe"),
        r"C:\Program Files\KiCad\10.0\bin\kicad-cli.exe",
    ]
    for c in candidates:
        if c and Path(c).exists():
            return c
    sys.exit("kicad-cli が見つからない。環境変数 KICAD_CLI で場所を指定する")


def run(cli, *args):
    r = subprocess.run([cli, *args], capture_output=True, text=True, encoding="utf-8", errors="replace")
    if r.returncode not in (0, 5):  # 5 は「違反あり」
        sys.exit(f"kicad-cli {' '.join(args)} が失敗した\n{r.stdout}\n{r.stderr}")


def content_box(src):
    """PDF / SVG の 1 ページ目で、描かれたものが入る範囲。"""
    page = pymupdf.open(src)[0]
    box = pymupdf.Rect()
    for d in page.get_drawings():
        box |= d["rect"]
    for b in page.get_text("blocks"):
        box |= pymupdf.Rect(b[:4])
    return box, page.rect


def to_png(src, out, width_px):
    """PDF / SVG の 1 ページ目を、描かれたものが全部入るように切り出して PNG にする。"""
    box, page_rect = content_box(src)
    box = (box + (-MARGIN_PT, -MARGIN_PT, MARGIN_PT, MARGIN_PT)) & page_rect
    page = pymupdf.open(src)[0]
    zoom = width_px / box.width
    page.get_pixmap(matrix=pymupdf.Matrix(zoom, zoom), clip=box, alpha=False).save(out)


def raster(src, clip, zoom):
    pix = pymupdf.open(src)[0].get_pixmap(matrix=pymupdf.Matrix(zoom, zoom), clip=clip, alpha=True)
    return Image.frombytes("RGBA", (pix.width, pix.height), pix.samples)


def wire_layers(pcb_text):
    """面と色の名前が付いた層（被覆線_裏_黒 など）。{面: [(層, 色, その層にある線の名前)]}"""
    nets = {}
    for layer, net in re.findall(r'\(segment\s.*?\(layer "([^"]+)"\)\s*\(net "([^"]*)"\)', pcb_text, flags=re.S):
        nets.setdefault(layer, set()).add(net.lstrip("/"))
    sides = {"表": [], "裏": []}
    for layer, side, color in re.findall(r'\(\d+ "(In\d+\.Cu)" signal "被覆線_(表|裏)_(.)"\)', pcb_text):
        if color in WIRE_COLORS:
            sides[side].append((layer, color, sorted(nets.get(layer, []))))
    return sides


def legend_font(size):
    """凡例の文字。日本語の字体がなければ、英数字だけの字体にする。"""
    for name in ("meiryo.ttc", "YuGothM.ttc", "msgothic.ttc", "NotoSansCJK-Regular.ttc"):
        try:
            return ImageFont.truetype(name, size)
        except OSError:
            pass
    return ImageFont.load_default(size=size)


SIDES = {  # 面: (出力の名前, 板・印字の層, パッドの層, 左右反転するか, パッドの上に白で描く層)
    "表": ("front", "Edge.Cuts,User.1,F.SilkS,F.Fab", "F.Cu", False, None),
    "裏": ("back", "Edge.Cuts,User.1,B.SilkS,B.Fab", "B.Cu", True, "User.2"),  # User.2：裏から見たパッドの名前
}


def side_with_wires(cli, pcb, out, common, side, wires, width_px=1400):
    """その面の図：板・穴・印字の上に、被覆線を色で塗って重ね、いちばん上に裸の線とパッドを銅の色で描く。"""
    name, base_layers, pad_layer, mirror, label_layer = SIDES[side]
    common = common + (["--mirror"] if mirror else [])
    run(cli, "pcb", "export", "svg", *common, "-l", base_layers, "-o", str(out / f"{name}-base.svg"), str(pcb))
    run(cli, "pcb", "export", "svg", *common, "--black-and-white", "-l", pad_layer,
        "-o", str(out / f"{name}-pads.svg"), str(pcb))
    if label_layer:
        run(cli, "pcb", "export", "svg", *common, "--black-and-white", "-l", label_layer,
            "-o", str(out / f"{name}-labels.svg"), str(pcb))
    for layer, _, _ in wires:
        run(cli, "pcb", "export", "svg", *common, "--black-and-white", "-l", layer,
            "-o", str(out / f"{name}-{layer}.svg"), str(pcb))
    files = [out / f"{name}-base.svg", out / f"{name}-pads.svg"] + [out / f"{name}-{l}.svg" for l, _, _ in wires]

    box, page_rect = content_box(files[0])
    for f in files[1:]:
        box |= content_box(f)[0]
    box = (box + (-MARGIN_PT, -MARGIN_PT, MARGIN_PT, MARGIN_PT)) & page_rect
    zoom = width_px / box.width

    img = Image.new("RGBA", (round(box.width * zoom), round(box.height * zoom)), (255, 255, 255, 255))
    img.alpha_composite(raster(files[0], box, zoom).resize(img.size))
    for layer, color, _ in wires:
        mask = raster(out / f"{name}-{layer}.svg", box, zoom).resize(img.size).getchannel("A")
        img.paste((70, 70, 70, 255), mask=mask.filter(ImageFilter.MaxFilter(5)))  # 白い線も見えるように縁を付ける
        img.paste(WIRE_COLORS[color] + (255,), mask=mask)
    mask = raster(files[1], box, zoom).resize(img.size).getchannel("A")
    img.paste((70, 70, 70, 255), mask=mask.filter(ImageFilter.MaxFilter(3)))
    img.paste(COPPER + (255,), mask=mask)
    if label_layer:
        mask = raster(out / f"{name}-labels.svg", box, zoom).resize(img.size).getchannel("A")
        img.paste((255, 255, 255, 255), mask=mask)

    # 凡例（色と線の名前）
    font = legend_font(24)
    entries = [(WIRE_COLORS[c], f"{c} " + (", ".join(nets) or "-")) for _, c, nets in wires]
    entries.append((COPPER, "裸の線・パッド"))
    row_h, cols = 40, 4
    rows = (len(entries) + cols - 1) // cols
    legend = Image.new("RGBA", (img.width, rows * row_h + 20), (255, 255, 255, 255))
    d = ImageDraw.Draw(legend)
    col_w = img.width // cols
    for i, (rgb, caption) in enumerate(entries):
        x, y = 20 + (i % cols) * col_w, 10 + (i // cols) * row_h
        d.rectangle((x, y + 6, x + 44, y + 26), fill=rgb, outline=(70, 70, 70), width=2)
        d.text((x + 56, y), caption, fill=(30, 30, 30), font=font)
    full = Image.new("RGB", (img.width, img.height + legend.height), "white")
    full.paste(img.convert("RGB"), (0, 0))
    full.paste(legend.convert("RGB"), (0, img.height))
    full.save(out / f"{name}.png")


def summary(report):
    text = Path(report).read_text(encoding="utf-8", errors="replace")
    kinds = {}
    for k in re.findall(r"^\[([a-z_]+)\]", text, flags=re.M):
        kinds[k] = kinds.get(k, 0) + 1
    totals = [line.strip() for line in text.splitlines() if line.strip().startswith("**") and "Found" in line
              or "ERC messages" in line]
    return kinds, totals


def main(project_dir):
    cli = kicad_cli()
    proj = Path(project_dir)
    name = proj.resolve().name
    sch, pcb = proj / f"{name}.kicad_sch", proj / f"{name}.kicad_pcb"
    out = proj / "render"
    out.mkdir(exist_ok=True)

    run(cli, "sch", "erc", "--severity-all", "-o", str(out / "erc.rpt"), str(sch))
    run(cli, "pcb", "drc", "--schematic-parity", "--severity-all", "-o", str(out / "drc.rpt"), str(pcb))
    for rpt in ("erc.rpt", "drc.rpt"):
        kinds, totals = summary(out / rpt)
        print(f"{rpt}: {kinds or '指摘なし'}")
        for t in totals:
            print(f"  {t}")

    kicad_python = Path(cli).with_name("python.exe")
    grid = subprocess.run([str(kicad_python), "-I", str(Path(__file__).with_name("check_grid.py")), str(pcb)],
                          capture_output=True, text=True, encoding="utf-8", errors="replace")
    print("穴の検査：" + "\n".join(l for l in grid.stdout.splitlines() if l.strip()))

    run(cli, "sch", "export", "pdf", "-o", str(out / "schematic.pdf"), str(sch))
    to_png(out / "schematic.pdf", out / "schematic.png", 1800)

    # 穴の形は描かない（穴あき基板の穴は User.1 の輪の絵で見せる。本物の穴を描くと線の上に黒い点が重なる）
    common = ["--mode-single", "--page-size-mode", "1", "--exclude-drawing-sheet", "--drill-shape-opt", "0"]
    wires = wire_layers(pcb.read_text(encoding="utf-8"))
    for side, (name, _, _, mirror, _) in SIDES.items():
        if wires[side]:
            side_with_wires(cli, pcb, out, common, side, wires[side])
        else:
            layers = FRONT_LAYERS if side == "表" else BACK_LAYERS
            run(cli, "pcb", "export", "svg", *common, *(["--mirror"] if mirror else []), "-l", layers,
                "-o", str(out / f"{name}.svg"), str(pcb))
            to_png(out / f"{name}.svg", out / f"{name}.png", 1400)

    for side in ("top", "bottom"):
        run(cli, "pcb", "render", "--side", side, "--quality", "high", "--width", "1400", "--height", "1000",
            "--background", "opaque", "--use-board-stackup-colors", "-o", str(out / f"3d-{side}.png"), str(pcb))

    print(f"出力：{out}")


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    main(sys.argv[1])

"""M5Stack Module13.2 Proto（M032）V1.2 の基板を、KiCad の部品（フットプリント）として生成する。

このスクリプトが元のデータで、m5stack.pretty/Module13.2_Proto_V1.2.kicad_mod は生成物。
部品を直すときは、生成物ではなくこのスクリプトを直して、もう一度実行する。

    uv run --no-project -- python -I hardware/lib/gen_proto13_2.py

座標は基板の中心が原点、単位は mm、y は下向き（KiCad と同じ）。
表（F）は黒い面（M-Bus のソケットと印字がある面。部品を載せる側で、電池ボトムに向く）。
裏（B）は白い面（Core2 に向く）。

寸法の出どころ
- 外形と角の穴：公式の寸法図（角の穴は 44mm 間隔、径 3.1mm）
- 穴の格子・パッド・長穴：手元の基板（V1.2）の写真から読んだ。2.54mm の格子で、角の穴の中央が格子の中心に重なる
- 印字：手元の基板。M5Stack Basic の M-Bus のピン名（公式の Basic の表と一致）

穴の描き方
- M-Bus の脇のパッドだけを銅のパッドにする（番号は M-Bus の番号。回路図の線の名前が付く）
- ほかの穴は、銅のない本物の穴（NPTH）にする。3D の画像に穴として出る。
  実物の穴には銅の輪があるが、輪まで描くと、被覆線が穴の上を通るだけでショート扱いになるので描かない
- 2D の図のために、穴の輪を User.1 に絵として描く
"""

from pathlib import Path

P = 2.54  # 格子のピッチ
NAME = "Module13.2_Proto_V1.2"
OUT = Path(__file__).with_name("m5stack.pretty") / f"{NAME}.kicad_mod"


def col(k):
    """表から見て左から k 番目（0〜18）の列の x。"""
    return round(P * (k - 9), 3)


def row(m):
    """上から m 番目（0〜15）の行の y。M-Bus のコネクタは m = -2, -1。"""
    return round(P * (m - 6), 3)


# 穴あきの穴（銅のつながりのない穴）。表から見た列の番号を行ごとに書く。
PERF = {
    0: [0, 1, 17, 18],              # 真ん中は M-Bus のコネクタの足
    1: [0, 1, 17, 18],              # 真ん中は脇のパッド（奇数ピン）
    2: [0, 1, 17, 18],              # 真ん中は脇のパッド（偶数ピン）
    3: [0, 1, 17, 18],              # 真ん中は印字
    4: [0, 1] + list(range(4, 19)),  # 2・3 列は DC ジャック
    5: [0, 1] + list(range(4, 19)),
    6: [1] + list(range(4, 19)),     # 0 列は大きい穴（下の BIG_HOLE）
    7: [0, 1] + list(range(4, 19)),
    8: [0] + list(range(3, 19)),     # 1・2 列は HY2.0
    9: [0] + list(range(3, 19)),
    10: [0] + list(range(3, 19)),
    11: [0] + list(range(3, 19)),
    12: [0],                         # 真ん中は VH3.96 の端子の丸穴
    13: [],                          # VH3.96 の端子の長穴
    14: list(range(2, 17)),
    15: list(range(2, 17)),
}

# M-Bus の脇のパッドの印字（M5Stack Basic のピン名）。番号は M-Bus の番号。
SILK = {
    1: "GND", 2: "G35", 3: "GND", 4: "G36", 5: "GND", 6: "RST",
    7: "G23", 8: "G25", 9: "G19", 10: "G26", 11: "G18", 12: "3V3",
    13: "G3", 14: "G1", 15: "G16", 16: "G17", 17: "G21", 18: "G22",
    19: "G2", 20: "G5", 21: "G12", 22: "G13", 23: "G15", 24: "G0",
    25: "HPWR", 26: "G34", 27: "HPWR", 28: "5V", 29: "HPWR", 30: "BAT",
}


def mbus_pad_xy(n):
    """M-Bus の n 番のパッドの位置。1・2 番が右端。奇数はソケットに近い行。"""
    i = (n - 1) // 2
    return col(16 - i), row(1 if n % 2 else 2)


CORNER_HOLES = [(x, y) for x in (-22, 22) for y in (-22, 22)]  # 積み重ねのねじ穴、径 3.1
SCREW_HOLES = [(x, y) for x in (-22.6, 22.6) for y in (-18.5, 18.5)]  # 基板をケースに留める M2 のねじ
DC_SLOTS = [(-16.23, -5.3), (-16.23, -0.24), (-16.23, 2.73)]  # DC ジャックの長穴（横長）
BIG_HOLE = (-22.87, -0.43)  # 0 列 6 行あたりの大きい穴（格子から少しずれている）
HY20 = [(-18.88, 5.89 + 2.0 * i) for i in range(4)]  # HY2.0-4P（2.0mm ピッチ）
VH396_X = [round(3.96 * (4 - i), 2) for i in range(9)]  # VH3.96 の端子 1〜9（1 が右端）
VH396_HOLE_Y = row(12)
VH396_SLOT_Y = 17.05
MBUS_LEG_Y_TOP = -22.0      # 白い面の M-Bus のコネクタの足（上の列）
MBUS_LEG_Y_BOTTOM = -16.1   # 白い面の M-Bus のコネクタの足（下の列。上の段のパッドの 3.4mm 上）


def stroke(w):
    return f"(stroke (width {w}) (type solid))"


def line(x1, y1, x2, y2, layer, w):
    return f'(fp_line (start {x1} {y1}) (end {x2} {y2}) {stroke(w)} (layer "{layer}"))'


def circle(x, y, r, layer, w, fill):
    return f'(fp_circle (center {x} {y}) (end {round(x + r, 3)} {y}) {stroke(w)} (fill {"yes" if fill else "no"}) (layer "{layer}"))'


def arc(s, m, e, layer, w):
    return f'(fp_arc (start {s[0]} {s[1]}) (mid {m[0]} {m[1]}) (end {e[0]} {e[1]}) {stroke(w)} (layer "{layer}"))'


def text(s, x, y, layer, size=0.7, mirror=False, rot=0):
    j = " (justify mirror)" if mirror else ""
    u = " (unlocked yes)" if rot else ""  # 付けないと、KiCad が読める向きに直してしまう
    return (f'(fp_text user "{s}" (at {x} {y} {rot}){u} (layer "{layer}") '
            f'(effects (font (size {size} {size}) (thickness {round(size * 0.15, 3)})){j}))')


def npth(x, y, w, h=None):
    """銅のない穴。h を付けると長穴。"""
    h = h or w
    if w == h:
        return f'(pad "" np_thru_hole circle (at {x} {y}) (size {w} {w}) (drill {w}) (layers "*.Cu"))'
    return f'(pad "" np_thru_hole oval (at {x} {y}) (size {w} {h}) (drill oval {w} {h}) (layers "*.Cu"))'


def hole_mark(x, y):
    """穴あきの穴。本物の穴（径 1mm）と、2D の図のための輪の絵。"""
    return [npth(x, y, 1.0), circle(x, y, 0.85, "User.1", 0.15, False), circle(x, y, 0.5, "User.1", 0, True)]


def outline(half=25.0, r=3.0):
    """角を丸めた外形。"""
    h, c = half, round(half - r, 3)
    d = round(r * (1 - 0.70710678), 3)  # 円弧の中点までのずれ
    items = [
        line(-c, -h, c, -h, "Edge.Cuts", 0.1), line(h, -c, h, c, "Edge.Cuts", 0.1),
        line(c, h, -c, h, "Edge.Cuts", 0.1), line(-h, c, -h, -c, "Edge.Cuts", 0.1),
    ]
    for sx, sy in ((1, -1), (1, 1), (-1, 1), (-1, -1)):
        start = (sx * c, sy * h) if sx * sy < 0 else (sx * h, sy * c)
        end = (sx * h, sy * c) if sx * sy < 0 else (sx * c, sy * h)
        mid = (round(sx * (h - d), 3), round(sy * (h - d), 3))
        items.append(arc(start, mid, end, "Edge.Cuts", 0.1))
    return items


def build():
    items = []
    items += outline()

    # 穴あきの穴
    for m, ks in PERF.items():
        for k in ks:
            items += hole_mark(col(k), row(m))

    # M-Bus のコネクタ（2x15。電池ボトムのピンを受ける）。つなぐ対象ではないので絵だけ
    x0, x1 = col(2) - P / 2, col(16) + P / 2
    y0, y1 = row(-2) - P / 2, row(-1) + P / 2
    for a, b in (((x0, y0), (x1, y0)), ((x1, y0), (x1, y1)), ((x1, y1), (x0, y1)), ((x0, y1), (x0, y0))):
        items.append(line(round(a[0], 3), round(a[1], 3), round(b[0], 3), round(b[1], 3), "F.Fab", 0.15))
    for k in range(2, 17):
        for m in (-2, -1):
            items.append(circle(col(k), row(m), 0.4, "F.Fab", 0.1, False))

    # 白い面の M-Bus のコネクタ：オスのピンの台と、外へ 1.7mm ほど出ている足（写真から読んだ）。
    # 足は M-Bus の信号の銅だが、つなぐ対象ではないので絵だけ。白い面に線を通すときはよける
    for a, b in (((x0, y0), (x1, y0)), ((x1, y0), (x1, y1)), ((x1, y1), (x0, y1)), ((x0, y1), (x0, y0))):
        items.append(line(round(a[0], 3), round(a[1], 3), round(b[0], 3), round(b[1], 3), "B.Fab", 0.15))
    for k in range(2, 17):
        for leg_y in (MBUS_LEG_Y_TOP, MBUS_LEG_Y_BOTTOM):
            x = col(k)
            items += [line(round(x - 0.45, 3), round(leg_y - 0.45, 3), round(x + 0.45, 3), round(leg_y - 0.45, 3), "B.Fab", 0.1),
                      line(round(x + 0.45, 3), round(leg_y - 0.45, 3), round(x + 0.45, 3), round(leg_y + 0.45, 3), "B.Fab", 0.1),
                      line(round(x + 0.45, 3), round(leg_y + 0.45, 3), round(x - 0.45, 3), round(leg_y + 0.45, 3), "B.Fab", 0.1),
                      line(round(x - 0.45, 3), round(leg_y + 0.45, 3), round(x - 0.45, 3), round(leg_y - 0.45, 3), "B.Fab", 0.1)]
    items.append(text("M-Bus", 0, round(y0 - 0.9, 3), "F.Fab", 1.0))

    # 脇のパッドの印字（GND と HPWR は 3 本ぶんにまとめて 1 つ）
    for n, s in SILK.items():
        if s in ("GND", "HPWR") and n not in (3, 27):
            continue
        x, y = mbus_pad_xy(n)
        ty = row(0) if n % 2 else row(3)
        items.append(text(s, x, ty, "F.SilkS", 0.8))

    # 積み重ねのねじ穴と、基板を留めるねじの穴
    for x, y in CORNER_HOLES:
        items.append(f'(pad "" np_thru_hole circle (at {x} {y}) (size 3.1 3.1) (drill 3.1) (layers "*.Cu" "*.Mask"))')
    for x, y in SCREW_HOLES:
        items.append(f'(pad "" np_thru_hole circle (at {x} {y}) (size 2.2 2.2) (drill 2.2) (layers "*.Cu" "*.Mask"))')

    # DC ジャック・大きい穴・HY2.0（今はつながない。穴と絵だけ）
    for x, y in DC_SLOTS:
        items.append(npth(x, y, 2.0, 1.0))
        items.append(line(round(x - 0.5, 3), y, round(x + 0.5, 3), y, "User.1", 1.0))
    items.append(npth(BIG_HOLE[0], BIG_HOLE[1], 1.6))
    items.append(circle(BIG_HOLE[0], BIG_HOLE[1], 0.8, "User.1", 0, True))
    for x, y in HY20:
        items.append(npth(x, round(y, 3), 0.8))
        items.append(circle(x, round(y, 3), 0.4, "User.1", 0, True))

    # VH3.96 の端子（丸穴と長穴がつながった形）。番号は印字のとおり右端が 1。今はつながない
    for i, x in enumerate(VH396_X, start=1):
        items += hole_mark(x, VH396_HOLE_Y)
        items.append(npth(x, VH396_SLOT_Y, 1.2, 2.2))
        items.append(line(x, VH396_HOLE_Y, x, VH396_SLOT_Y, "User.1", 0.6))
        items.append(line(x, round(VH396_SLOT_Y - 0.55, 3), x, round(VH396_SLOT_Y + 0.55, 3), "User.1", 1.2))
        items.append(text(str(i), round(x - 1.15, 3), round(VH396_HOLE_Y - 1.1, 3), "F.SilkS", 0.8))

    # 白い面の目印。M-Bus を上にすると、上下が逆さまになる
    items.append(text("PROTO-13.2", -10.8, -7.6, "B.SilkS", 1.5, mirror=True, rot=180))

    # 白い面には印字がないので、裏の図のために、脇のパッドの中に黒い面の印字名を User.2 に描く（裏から読める向き）
    for n, s in SILK.items():
        x, y = mbus_pad_xy(n)
        items.append(text(s, x, y, "User.2", 0.5 if len(s) < 4 else 0.4, mirror=True))

    # 脇のパッド（番号は M-Bus の番号）。ここだけが本物の銅。
    # GND の 1・3・5 番は Core2 の中でつながっているので、jumper_pad_groups でつながったものとして扱う
    pads = []
    for n in range(1, 31):
        x, y = mbus_pad_xy(n)
        pads.append(f'(pad "{n}" thru_hole roundrect (at {x} {y}) (size 1.8 1.8) (drill 1) '
                    f'(layers "*.Cu" "*.Mask") (roundrect_rratio 0.25) (remove_unused_layers no))')

    head = f"""(footprint "{NAME}"
\t(version 20260206)
\t(generator "gen_proto13_2.py")
\t(layer "F.Cu")
\t(descr "M5Stack Module13.2 Proto (M032) V1.2 board. Front = black side (socket side). Generated by gen_proto13_2.py")
\t(tags "M5Stack proto perfboard M-Bus")
\t(property "Reference" "BRD**" (at 0 -26.5 0) (layer "F.SilkS") (hide yes) (effects (font (size 1 1) (thickness 0.15))))
\t(property "Value" "{NAME}" (at 0 26.5 0) (layer "F.Fab") (hide yes) (effects (font (size 1 1) (thickness 0.15))))
\t(attr through_hole exclude_from_pos_files exclude_from_bom)
\t(duplicate_pad_numbers_are_jumpers no)
\t(jumper_pad_groups ("1" "3" "5"))
"""
    body = "".join(f"\t{s}\n" for s in items + pads)
    return head + body + "\t(embedded_fonts no)\n)\n"


if __name__ == "__main__":
    OUT.parent.mkdir(parents=True, exist_ok=True)
    OUT.write_text(build(), encoding="utf-8", newline="\n")
    print(OUT)

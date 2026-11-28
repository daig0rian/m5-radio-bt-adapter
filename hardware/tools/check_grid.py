"""穴あき基板で、部品の足と、空き穴をくぐる位置（ビア）が、すべて基板の穴の上にあるかを確かめる。

穴あき基板の小さい穴は、DRC で重なりを指摘しない設定にしている（*.kicad_dru）。
そのままだと足が穴からずれても気づけないので、ここで確かめる。

KiCad に付いている Python で実行する（pcbnew を使うため）。render.py からも呼ぶ。

    "<KiCad>/bin/python.exe" -I hardware/tools/check_grid.py <基板.kicad_pcb> [穴あき基板の参照番号（既定 BRD1）]

ずれがあれば一覧を出して、終了コード 1 で終わる。
"""

import sys

import pcbnew


def key(p):
    """位置を 0.01mm 単位にまるめて比べる。"""
    return (round(pcbnew.ToMM(p.x), 2), round(pcbnew.ToMM(p.y), 2))


def main(board_path, perf_ref="BRD1"):
    board = pcbnew.LoadBoard(board_path)
    perf = next((fp for fp in board.GetFootprints() if fp.GetReference() == perf_ref), None)
    if perf is None:
        print(f"穴あき基板（{perf_ref}）がないので、穴の上にあるかは確かめない")
        return
    holes = {key(p.GetPosition()) for p in perf.Pads() if p.HasHole()}

    off = []
    for fp in board.GetFootprints():
        if fp is perf:
            continue
        for p in fp.Pads():
            if p.HasHole() and key(p.GetPosition()) not in holes:
                off.append(f"{fp.GetReference()} の {p.GetNumber()} 番 {key(p.GetPosition())}")
    for t in board.GetTracks():
        if t.GetClass() == "PCB_VIA" and key(t.GetPosition()) not in holes:
            off.append(f"ビア（{t.GetNetname()}）{key(t.GetPosition())}")

    if off:
        print("穴の上にない足・ビア：")
        for s in off:
            print(f"  {s}")
        sys.exit(1)
    print("部品の足とビアは、すべて穴の上にある")


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    main(*sys.argv[1:])

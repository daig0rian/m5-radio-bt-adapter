"""回路図のネットリストに合わせて、基板の部品と線の名前を更新する。

KiCad の画面の「回路図から基板を更新（F8）」の代わりに、画面を開かずに使う。
- 基板にない部品は、ライブラリから読んで基板の外（左上）に置く。置き場所は別に決める
- 部品の値・ライブラリの名前・回路図とのひも付け（path）を、回路図に合わせる
- 各パッドに、ネットリストどおりの線の名前を付ける
- 回路図にない部品は消さずに、名前を表示するだけ
- --refresh を付けると、基板にある部品をライブラリから入れ直す（位置・向き・面は保つ）。
  画面の「ライブラリからフットプリントを更新」にあたる。ライブラリの部品を直したときに使う

KiCad に付いている Python で実行する（pcbnew を使うため）。

    "<KiCad>/bin/python.exe" -I hardware/tools/update_pcb.py [--refresh] <基板.kicad_pcb> <ネットリスト.net>

ネットリストは kicad-cli sch export netlist で作る（KiCad の S 式の形式）。
"""

import os
import re
import sys
from pathlib import Path

import pcbnew


def parse_sexpr(text):
    """S 式を入れ子のリストにする。文字列は str、それ以外の語も str のまま。"""
    tokens = re.findall(r'\(|\)|"(?:\\.|[^"\\])*"|[^\s()]+', text)
    stack = [[]]
    for t in tokens:
        if t == "(":
            stack.append([])
        elif t == ")":
            done = stack.pop()
            stack[-1].append(done)
        elif t.startswith('"'):
            stack[-1].append(t[1:-1].replace('\\"', '"'))
        else:
            stack[-1].append(t)
    return stack[0][0]


def children(node, key):
    return [c for c in node if isinstance(c, list) and c and c[0] == key]


def child_value(node, key, default=None):
    c = children(node, key)
    return c[0][1] if c and len(c[0]) > 1 else default


def read_netlist(path):
    root = parse_sexpr(Path(path).read_text(encoding="utf-8"))
    comps = {}
    for comp in children(children(root, "components")[0], "comp"):
        ref = child_value(comp, "ref")
        sheet = children(comp, "sheetpath")[0]
        comps[ref] = {
            "value": child_value(comp, "value", ""),
            "footprint": child_value(comp, "footprint", ""),
            "path": child_value(sheet, "tstamps", "/") + child_value(comp, "tstamps", ""),
        }
    pad_nets = {}
    for net in children(children(root, "nets")[0], "net"):
        name = child_value(net, "name")
        for node in children(net, "node"):
            pad_nets[(child_value(node, "ref"), child_value(node, "pin"))] = name
    return comps, pad_nets


def footprint_libs(board_path):
    """ライブラリの名前から、フットプリントのフォルダを引く表を作る。プロジェクトの表を優先する。"""
    # pcbnew.py は <KiCad>/10.0/bin/Lib/site-packages にある
    kicad_share = Path(pcbnew.__file__).resolve().parents[3] / "share" / "kicad"
    env = {
        "KIPRJMOD": str(Path(board_path).resolve().parent),
        "KICAD10_FOOTPRINT_DIR": os.environ.get("KICAD10_FOOTPRINT_DIR", str(kicad_share / "footprints")),
    }
    tables = [Path(board_path).resolve().parent / "fp-lib-table"]
    user_table = Path(os.environ.get("APPDATA", "")) / "kicad" / "10.0" / "fp-lib-table"
    tables.append(user_table if user_table.exists() else kicad_share / "template" / "fp-lib-table")
    libs = {}
    for table in tables:
        if not table.exists():
            continue
        for lib in children(parse_sexpr(table.read_text(encoding="utf-8")), "lib"):
            name, uri = child_value(lib, "name"), child_value(lib, "uri")
            uri = re.sub(r"\$\{(\w+)\}", lambda m: env.get(m.group(1), m.group(0)), uri)
            libs.setdefault(name, uri)
    return libs


def load_footprint(libs, ref, lib_id):
    nick, name = lib_id.split(":", 1)
    fp = pcbnew.FootprintLoad(libs[nick], name)
    if fp is None:
        sys.exit(f"{ref}: フットプリント {lib_id} が見つからない")
    fp.SetReference(ref)
    return fp


def main(board_path, netlist_path, refresh=False):
    board = pcbnew.LoadBoard(board_path)
    comps, pad_nets = read_netlist(netlist_path)
    libs = footprint_libs(board_path)
    on_board = {fp.GetReference(): fp for fp in board.GetFootprints()}

    staging_y = 0
    for ref, c in sorted(comps.items()):
        nick, name = c["footprint"].split(":", 1)
        fp = on_board.get(ref)
        if fp is None:
            fp = load_footprint(libs, ref, c["footprint"])
            fp.SetPosition(pcbnew.VECTOR2I(pcbnew.FromMM(20), pcbnew.FromMM(20 + staging_y)))
            staging_y += 15
            board.Add(fp)
            print(f"追加：{ref}（{c['footprint']}）")
        elif refresh:
            new = load_footprint(libs, ref, c["footprint"])
            if fp.IsFlipped():
                new.Flip(new.GetPosition(), pcbnew.FLIP_DIRECTION_TOP_BOTTOM)
            new.SetPosition(fp.GetPosition())
            new.SetOrientation(fp.GetOrientation())
            # 参照番号と値の文字は、表示するか・位置を前のまま引き継ぐ
            for old_t, new_t in ((fp.Reference(), new.Reference()), (fp.Value(), new.Value())):
                new_t.SetVisible(old_t.IsVisible())
                new_t.SetPosition(old_t.GetPosition())
            board.Remove(fp)
            board.Add(new)
            fp = new
            print(f"入れ直し：{ref}（{c['footprint']}）")
        fp.SetValue(c["value"])
        fp.SetFPID(pcbnew.LIB_ID(nick, name))
        fp.SetPath(pcbnew.KIID_PATH(c["path"]))
        for pad in fp.Pads():
            if not pad.GetNumber():
                continue
            net_name = pad_nets.get((ref, pad.GetNumber()))
            if net_name is None:
                pad.SetNetCode(0)
                continue
            net = board.FindNet(net_name)
            if net is None:
                net = pcbnew.NETINFO_ITEM(board, net_name)
                board.Add(net)
            pad.SetNet(net)

    for ref in sorted(set(on_board) - set(comps)):
        print(f"回路図にない部品：{ref}（消していない）")

    pcbnew.SaveBoard(board_path, board)
    print(f"保存：{board_path}")


if __name__ == "__main__":
    args = [a for a in sys.argv[1:] if a != "--refresh"]
    main(args[0], args[1], refresh="--refresh" in sys.argv[1:])

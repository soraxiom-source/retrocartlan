"""
スーパーマリオアドバンス4 の e カード用の補助 (まめさんの sma4-ecard ツールを使う)。

- e カードの一覧: ステージ置き場のカードを、本物のカード番号に直し (北米版セーブ由来のものはセーブ内の番号が入っている)、
  日本語名を付けて返す。sma4-ecard の courses.library() と同じ。
- ステージ名の日本語化: 北米版のカードを日本版で受け取ると、名前が英語の文字表のまま入って読めない。
  ステージ名はカードの圧縮データの中にあるので、カードではなく、受け取った後のセーブの名前一覧を書き直す。
  セーブに入っているステージの中身をステージ置き場のカードと照らし合わせて、どのカードかを決める。

sma4-ecard が無い環境では何もしない (available() が False)。
"""

import logging
import sys
from pathlib import Path

log = logging.getLogger("rclan")
TOOL_DIR = Path.home() / "Desktop/claude/sma4-ecard"
_mods = None


def _load():
    global _mods
    if _mods is None:
        try:
            if str(TOOL_DIR) not in sys.path:
                sys.path.insert(0, str(TOOL_DIR))
            import courses
            import sma4save
            _mods = (sma4save, courses)
        except Exception as e:
            log.info("sma4-ecard を読み込めません: %s", e)
            _mods = False
    return _mods


def available():
    return bool(_load())


def is_sma4(game):
    return bool(game) and game.get("platform") == "GBA" and str(game.get("code", "")).startswith("AX4")


def library():
    """[(識別子, 表示名, 2112 バイト)]"""
    m = _load()
    if not m:
        return []
    out = []
    for f, data, info in m[1].library():
        out.append((f.name, f"{info['world_e']}  {info['ja']}", data))
    return out


def japanese_names(save):
    """日本版セーブのステージ名を日本語にした新しいセーブを返す。変える所が無ければ None"""
    m = _load()
    if not m or len(save) != 0x20000 or save[:6] != b"SMA4MW" or save[6:7] != b"J":
        return None
    sma4save, courses = m
    # ステージの中身 (先頭の番号を除く) → 日本語名
    by_body = {}
    for f, data, info in courses.library():
        by_body[bytes(data[sma4save.BIN_HEADER + 1:])] = info["ja"]
    out = bytearray(save)
    # ステージの置き場 (0x6000〜 と 0x16000〜) と、本体ブロック内の特別枠 (+0x800) にあるカード
    cards = []
    for _, off in sma4save.slots(out):
        c = sma4save.card_at(out, off)
        if c:
            cards.append(c)
    for base in (0, 0x10000):
        c = sma4save.card_at(out, base + sma4save.SPECIAL_SLOT)
        if c:
            cards.append(c)
    names = {}
    for c in cards:
        ja = by_body.get(bytes(c[1:]))
        if ja and 0 < c[0] <= sma4save.NAME_COUNT:
            try:
                enc = sma4save.encode_name_jp(ja)
            except ValueError:
                continue
            names[c[0]] = enc + bytes(sma4save.NAME_LEN - len(enc))
    changed = False
    for base in (0, 0x10000):   # ゲームは 2 か所に交互に保存するので、両方の名前一覧を直す
        if out[base:base + 6] != b"SMA4MW":
            continue
        touched = False
        for sid, new in names.items():
            o = base + sma4save.NAME_BASE + sma4save.NAME_LEN * (sid - 1)
            if bytes(out[o:o + sma4save.NAME_LEN]) != new:
                out[o:o + sma4save.NAME_LEN] = new
                touched = True
        if touched:
            sma4save.fix_sector(out, base)
            changed = True
    return bytes(out) if changed else None

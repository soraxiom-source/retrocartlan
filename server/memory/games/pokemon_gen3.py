"""
ポケモン 第 3 世代 (エメラルド / ファイアレッド・リーフグリーン / ルビー・サファイア)。

アドレスは言語版ごとに違うので固定で持たず、メモリを探して見つける:
  手持ち     EWRAM を 100 バイト単位で調べ、暗号を解いたチェックサムが合う並びを探す。
             エメラルドは手持ちの数 (1 バイト) が手持ちの 3 バイト前にあるので、それで確かめる
  戦闘の相手 手持ちから決まった距離 (エメラルドは +600) にある
  位置       IWRAM にある SaveBlock1 / SaveBlock2 へのポインタの組を探す。
             SaveBlock2 のトレーナー ID が手持ちの親 ID と一致するものを本物とみなす
エメラルドはセーブデータの位置が時々動く (ポインタの位置は動かない) ので、位置は毎回ポインタからたどる。

ポケモン 1 匹 100 バイトの形 (pokeemerald の struct Pokemon):
  0 性格値 / 4 親 ID / 8 ニックネーム[10] / 18 言語 / 19 フラグ / 20 親名[7] / 28 チェックサム
  32〜79 暗号化された 4 つの部分 (成長・技・努力値・その他)。順番は性格値 % 24、鍵は 性格値 ^ 親 ID
  80 状態異常 / 84 レベル / 86 HP / 88 最大 HP / 90 攻撃 / 92 防御 / 94 素早さ / 96 特攻 / 98 特防
"""

import struct

from .base import GameDefinition, GameError
from .gen3_text import decode

EWRAM, EWRAM_SIZE = 0x02000000, 0x40000
IWRAM, IWRAM_SIZE = 0x03000000, 0x8000
MON_SIZE = 100
PARTY_BYTES = MON_SIZE * 6

_ORDERS = ["GAEM", "GAME", "GEAM", "GEMA", "GMAE", "GMEA", "AGEM", "AGME", "AEGM", "AEMG", "AMGE", "AMEG",
           "EGAM", "EGMA", "EAGM", "EAMG", "EMGA", "EMAG", "MGAE", "MGEA", "MAGE", "MAEG", "MEGA", "MEAG"]

NATURES = ["がんばりや", "さみしがり", "ゆうかん", "いじっぱり", "やんちゃ", "ずぶとい", "すなお", "のんき", "わんぱく",
           "のうてんき", "おくびょう", "せっかち", "まじめ", "ようき", "むじゃき", "ひかえめ", "おっとり", "れいせい",
           "てれや", "うっかりや", "おだやか", "おとなしい", "なまいき", "しんちょう", "きまぐれ"]
STATS = ["hp", "atk", "def", "spe", "spa", "spd"]          # 個体値・努力値の並び (素早さが 4 番目)
STAT_NAMES = {"hp": "HP", "atk": "こうげき", "def": "ぼうぎょ", "spe": "すばやさ", "spa": "とくこう", "spd": "とくぼう"}

# 版ごとの違い: 手持ちから見た戦闘相手の位置、手持ちの数が手持ちの何バイト前にあるか (無ければ None)
# エメラルド以外は海外版の解析結果からの推定で、実機では未確認
VARIANTS = {
    "BPE": {"name": "ポケットモンスター エメラルド", "enemy_offset": 600, "count_offset": -3},
    "BPR": {"name": "ポケットモンスター ファイアレッド", "enemy_offset": -600, "count_offset": None},
    "BPG": {"name": "ポケットモンスター リーフグリーン", "enemy_offset": -600, "count_offset": None},
    "AXV": {"name": "ポケットモンスター ルビー", "enemy_offset": 608, "count_offset": None},
    "AXP": {"name": "ポケットモンスター サファイア", "enemy_offset": 608, "count_offset": None},
}


# ---------------------------------------------------------------- 1 匹分の読み書き
def _decrypt(raw):
    pid, otid = struct.unpack_from("<II", raw, 0)
    key = pid ^ otid
    words = struct.unpack_from("<12I", raw, 32)
    plain = struct.pack("<12I", *(w ^ key for w in words))
    order = _ORDERS[pid % 24]
    return {c: plain[i * 12:(i + 1) * 12] for i, c in enumerate(order)}


def _checksum(subs):
    data = b"".join(subs[c] for c in "GAEM")
    return sum(struct.unpack("<24H", data)) & 0xFFFF


def _encrypt(raw, subs):
    """subs (平文の 4 部分) を暗号化して raw に戻し、チェックサムも直した新しい bytes を返す。"""
    raw = bytearray(raw)
    pid, otid = struct.unpack_from("<II", raw, 0)
    key = pid ^ otid
    order = _ORDERS[pid % 24]
    plain = b"".join(subs[c] for c in order)
    words = struct.unpack("<12I", plain)
    struct.pack_into("<12I", raw, 32, *(w ^ key for w in words))
    struct.pack_into("<H", raw, 28, _checksum(subs))
    return bytes(raw)


def is_valid_mon(raw):
    """100 バイトが「中身のある手持ちのポケモン」として筋が通っているか。"""
    if len(raw) < MON_SIZE:
        return False
    pid = struct.unpack_from("<I", raw, 0)[0]
    level, hp, max_hp = raw[84], *struct.unpack_from("<HH", raw, 86)
    if pid == 0 or not 1 <= level <= 100 or max_hp == 0 or hp > max_hp:
        return False
    subs = _decrypt(raw)
    if _checksum(subs) != struct.unpack_from("<H", raw, 28)[0]:
        return False
    species = struct.unpack_from("<H", subs["G"], 0)[0]
    return 0 < species <= 440


def parse_mon(raw):
    if not is_valid_mon(raw):
        return None
    pid, otid = struct.unpack_from("<II", raw, 0)
    subs = _decrypt(raw)
    species, item, exp = struct.unpack_from("<HHI", subs["G"], 0)
    friendship = subs["G"][9]
    moves = list(struct.unpack_from("<4H", subs["A"], 0))
    pp = list(subs["A"][8:12])
    evs = dict(zip(STATS, subs["E"][0:6]))
    iv_word = struct.unpack_from("<I", subs["M"], 4)[0]
    ivs = {s: (iv_word >> (5 * i)) & 31 for i, s in enumerate(STATS)}
    tid, sid = otid & 0xFFFF, otid >> 16
    language = raw[18]
    stats = dict(zip(["hp", "max_hp", "atk", "def", "spe", "spa", "spd"], struct.unpack_from("<7H", raw, 86)))
    return {
        "pid": f"{pid:08X}",
        "nickname": decode(raw[8:18], japanese=language == 1),
        "ot_name": decode(raw[20:27], japanese=language == 1),
        "tid": tid, "sid": sid,
        "species": species,                # ゲーム内部の番号 (全国図鑑の番号とは 252 以降が違う)
        "held_item": item, "exp": exp, "friendship": friendship,
        "level": raw[84],
        "nature": NATURES[pid % 25],
        "ability_slot": (iv_word >> 31) & 1,
        "is_egg": bool((iv_word >> 30) & 1),
        "shiny": (tid ^ sid ^ (pid >> 16) ^ (pid & 0xFFFF)) < 8,
        "gender_value": pid & 0xFF,
        "moves": [{"id": m, "pp": p} for m, p in zip(moves, pp) if m],
        "ivs": ivs, "evs": evs, "stats": stats,
        "status": struct.unpack_from("<I", raw, 80)[0],
    }


def edit_mon(raw, field, value):
    """1 項目を書き換えた 100 バイトを返す。暗号化された部分はチェックサムまで直す。"""
    value = int(value)
    raw = bytearray(raw)
    plain = {"level": (84, "B", 1, 100), "hp": (86, "H", 0, 0xFFFF), "max_hp": (88, "H", 1, 0xFFFF),
             "atk": (90, "H", 0, 0xFFFF), "def": (92, "H", 0, 0xFFFF), "spe": (94, "H", 0, 0xFFFF),
             "spa": (96, "H", 0, 0xFFFF), "spd": (98, "H", 0, 0xFFFF)}
    if field in plain:
        off, fmt, lo, hi = plain[field]
        _check(field, value, lo, hi)
        struct.pack_into("<" + fmt, raw, off, value)
        return bytes(raw)
    subs = {k: bytearray(v) for k, v in _decrypt(raw).items()}
    if field.startswith("iv_") and field[3:] in STATS:
        _check(field, value, 0, 31)
        i = STATS.index(field[3:])
        w = struct.unpack_from("<I", subs["M"], 4)[0]
        w = (w & ~(31 << (5 * i))) | (value << (5 * i))
        struct.pack_into("<I", subs["M"], 4, w)
    elif field.startswith("ev_") and field[3:] in STATS:
        _check(field, value, 0, 255)
        subs["E"][STATS.index(field[3:])] = value
    elif field == "held_item":
        _check(field, value, 0, 0x3FF)
        struct.pack_into("<H", subs["G"], 2, value)
    elif field == "friendship":
        _check(field, value, 0, 255)
        subs["G"][9] = value
    elif field in ("move1", "move2", "move3", "move4"):
        _check(field, value, 0, 354)
        struct.pack_into("<H", subs["A"], 2 * (int(field[-1]) - 1), value)
    else:
        raise GameError(f"この項目は書き換えられません: {field}")
    return _encrypt(bytes(raw), {k: bytes(v) for k, v in subs.items()})


def _check(field, v, lo, hi):
    if not lo <= v <= hi:
        raise GameError(f"{field} は {lo}〜{hi} の範囲で指定してください")


# ---------------------------------------------------------------- 場所を探す
def find_party(ewram, count_offset=-3):
    """EWRAM 全体 (bytes) から手持ちの先頭の位置 (EWRAM 内のずらし) を探す。無ければ None。"""
    best = None
    for off in range(0, len(ewram) - PARTY_BYTES, 4):
        if not 1 <= ewram[off + 84] <= 100 or ewram[off:off + 4] == b"\0\0\0\0":
            continue
        n = 0
        while n < 6 and is_valid_mon(ewram[off + n * MON_SIZE:off + (n + 1) * MON_SIZE]):
            n += 1
        if n == 0:
            continue
        if count_offset is not None and off + count_offset >= 0 and ewram[off + count_offset] == n:
            return off
        if best is None or n > best[1]:
            best = (off, n)
    return best[0] if best else None


def find_saveblock_ptrs(iwram, ewram, otid):
    """IWRAM から SaveBlock1 / SaveBlock2 へのポインタが並んでいる位置を探す。"""
    for off in range(0, len(iwram) - 8, 4):
        p1, p2 = struct.unpack_from("<II", iwram, off)
        if not (EWRAM <= p1 < EWRAM + EWRAM_SIZE and EWRAM <= p2 < EWRAM + EWRAM_SIZE - 0x10):
            continue
        o2 = p2 - EWRAM
        if struct.unpack_from("<I", ewram, o2 + 0x0A)[0] == otid:
            return IWRAM + off
    return None


class PokemonGen3(GameDefinition):
    id = "pokemon_gen3"
    editable = {
        "level": "レベル", "hp": "HP", "max_hp": "最大 HP",
        **{s: STAT_NAMES[s] for s in ["atk", "def", "spa", "spd", "spe"]},
        **{f"iv_{s}": f"個体値 {STAT_NAMES[s]}" for s in STATS},
        **{f"ev_{s}": f"努力値 {STAT_NAMES[s]}" for s in STATS},
        "held_item": "持ち物 (番号)", "friendship": "なつき度",
        **{f"move{i}": f"技 {i} (番号)" for i in range(1, 5)},
    }

    def __init__(self, info):
        super().__init__(info)
        code = (info.get("game_code") or "")[:3]
        self.variant = VARIANTS[code]
        self.name = self.variant["name"] + ({"J": " (日本版)", "E": " (英語版)"}.get((info.get("game_code") or "    ")[3], ""))
        self.party_addr = None
        self.sb_ptr_addr = None

    @classmethod
    def matches(cls, info):
        return (info.get("system") or "").lower() == "gba" and (info.get("game_code") or "")[:3] in VARIANTS

    # ---- 場所の確定
    def locate(self, mem):
        ewram = mem.read(EWRAM, EWRAM_SIZE)
        off = find_party(ewram, self.variant["count_offset"])
        if off is None:
            raise GameError("手持ちのポケモンが見つかりません (ゲームを始めてから少し待ってください)")
        self.party_addr = EWRAM + off
        otid = struct.unpack_from("<I", ewram, off + 4)[0]
        iwram = mem.read(IWRAM, IWRAM_SIZE)
        self.sb_ptr_addr = find_saveblock_ptrs(iwram, ewram, otid)

    def _party_ok(self, raw):
        return is_valid_mon(raw[:MON_SIZE])

    def snapshot(self, mem):
        if self.party_addr is None:
            self.locate(mem)
        party_raw = mem.read(self.party_addr, PARTY_BYTES)
        if not self._party_ok(party_raw):          # セーブを読み込み直したなどで位置が変わった
            self.locate(mem)
            party_raw = mem.read(self.party_addr, PARTY_BYTES)
        enemy_addr = self.party_addr + self.variant["enemy_offset"]
        enemy_raw = mem.read(enemy_addr, PARTY_BYTES)
        snap = {
            "game": self.describe(),
            "addresses": {"party": f"{self.party_addr:08X}", "enemy": f"{enemy_addr:08X}",
                          "saveblock_ptrs": f"{self.sb_ptr_addr:08X}" if self.sb_ptr_addr else None},
            "party": _mons(party_raw),
            "enemy": _mons(enemy_raw),
            "player": None,
        }
        if self.sb_ptr_addr:
            p1, p2 = struct.unpack("<II", mem.read(self.sb_ptr_addr, 8))
            if EWRAM <= p1 < EWRAM + EWRAM_SIZE and EWRAM <= p2 < EWRAM + EWRAM_SIZE:
                x, y, group, num = struct.unpack("<hhbb", mem.read(p1, 6))
                sb2 = mem.read(p2, 0x0E)
                otid = struct.unpack_from("<I", sb2, 0x0A)[0]
                snap["player"] = {"name": decode(sb2[0:7], japanese=(self.info.get("game_code") or "")[3:] == "J"),
                                  "gender": "女の子" if sb2[8] else "男の子",
                                  "tid": otid & 0xFFFF, "sid": otid >> 16,
                                  "map_group": group, "map_num": num, "x": x, "y": y}
        return snap

    def write(self, mem, target, field, value):
        side, _, idx = target.partition(":")
        if side not in ("party", "enemy") or not idx.isdigit() or not 0 <= int(idx) < 6:
            raise GameError(f"書き換える相手の指定が正しくありません: {target}")
        if self.party_addr is None:
            self.locate(mem)
        base = self.party_addr + (self.variant["enemy_offset"] if side == "enemy" else 0)
        addr = base + int(idx) * MON_SIZE
        raw = mem.read(addr, MON_SIZE)
        if not is_valid_mon(raw):
            raise GameError("そこにはポケモンがいません")
        new = edit_mon(raw, field, value)
        changed = [i for i in range(MON_SIZE) if raw[i] != new[i]]
        if changed:
            lo, hi = min(changed), max(changed) + 1
            mem.write(addr + lo, new[lo:hi])
        return parse_mon(new)


def _mons(raw):
    out = []
    for i in range(6):
        m = parse_mon(raw[i * MON_SIZE:(i + 1) * MON_SIZE])
        if m:
            m["slot"] = i
            out.append(m)
    return out

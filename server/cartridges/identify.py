"""
ROM の中身から機種・タイトル・ゲームコードを判定する (読み取り装置に依存しない)。

装置 (レトロフリークなど) から分かるのは「ハード系統」までなので、
国内版 / 海外版 や GB / GBC の区別はここで ROM ヘッダから決める。
"""

import hashlib
import json
import struct
from pathlib import Path

SGX_LIST = Path(__file__).with_name("sgx_titles.json")


def sha256(b):
    return hashlib.sha256(b).hexdigest()


def _ascii(b):
    return b.split(b"\0")[0].decode("ascii", "replace").strip()


def gba(rom):
    h = rom[:0xC0]
    chk = (-(sum(h[0xA0:0xBD]) + 0x19)) & 0xFF
    return {
        "platform": "GBA", "title": _ascii(h[0xA0:0xAC]), "code": _ascii(h[0xAC:0xB0]),
        "maker": _ascii(h[0xB0:0xB2]), "version": h[0xBC], "header_ok": h[0xB2] == 0x96 and chk == h[0xBD],
    }


def gb(rom):
    h = rom[0x100:0x150]
    cgb = h[0x43]
    title_end = 0x3F if cgb & 0x80 else 0x44   # GBC はタイトル欄の末尾がメーカーコード・CGB フラグ
    chk = 0
    for b in rom[0x134:0x14D]:
        chk = (chk - b - 1) & 0xFF
    return {
        "platform": "GBC" if cgb & 0x80 else "GB", "title": _ascii(h[0x34:title_end]),
        "code": _ascii(h[0x3F:0x43]) if cgb & 0x80 and h[0x3F:0x43].isalnum() else "",
        "cart_type": h[0x47], "header_ok": chk == rom[0x14D], "cgb_only": cgb == 0xC0,
    }


def _snes_header_score(rom, off):
    if off + 0x30 > len(rom):
        return -1
    h = rom[off:off + 0x30]
    chk, comp = struct.unpack_from("<HH", h, 0x1E)
    score = 0
    if chk ^ comp == 0xFFFF:
        score += 4
    if all(0x20 <= c < 0x7F or c >= 0xA0 for c in h[:21]):
        score += 2
    if (h[0x15] & 0xE0) == 0x20:
        score += 1
    return score


def snes(rom):
    best = max((0x7FC0, 0xFFC0, 0x40FFC0), key=lambda o: _snes_header_score(rom, o))
    h = rom[best:best + 0x30] if best + 0x30 <= len(rom) else bytes(0x30)
    country = h[0x19]
    # 0=日本、1=北米、2 以降=欧州など
    region = "JP" if country == 0 else "US" if country == 1 else "EU"
    title = h[:21].decode("shift_jis", "replace").strip("\0 ")
    return {"platform": "SFC" if region == "JP" else "SNES", "title": title, "code": "",
            "region": region, "header_ok": _snes_header_score(rom, best) >= 4}


def md(rom):
    h = rom[0x100:0x200]
    region = _ascii(h[0xF0:0xF3])
    domestic = h[0x20:0x50].decode("shift_jis", "replace").strip()
    overseas = _ascii(h[0x50:0x80])
    jp_only = region.startswith("J") and not any(c in region for c in "UE48")
    return {"platform": "MD" if jp_only or not region else "GENESIS",
            "title": (domestic if jp_only else overseas) or domestic, "code": _ascii(h[0x80:0x8E]),
            "region": region, "header_ok": h[:4] == b"SEGA" or h[1:5] == b"SEGA"}


def _sgx_hashes():
    try:
        return {k.lower(): v for k, v in json.loads(SGX_LIST.read_text(encoding="utf-8")).items()}
    except (OSError, ValueError):
        return {}


def pce(rom, tg16=False):
    digest = sha256(rom)
    sgx = _sgx_hashes().get(digest)
    if sgx:
        return {"platform": "SGX", "title": sgx, "code": "", "header_ok": True}
    return {"platform": "TG16" if tg16 else "PCE", "title": "", "code": "", "header_ok": True}


def nes(rom):
    # iNES ヘッダが付いていればそれを読む (レトロフリーク経由ではドライバがヘッダを付ける)
    if rom[:4] == b"NES\x1a":
        mapper = (rom[6] >> 4) | (rom[7] & 0xF0)
        return {"platform": "FC", "title": "", "code": "", "mapper": mapper, "header_ok": True}
    return {"platform": "FC", "title": "", "code": "", "header_ok": True}


FAMILY_PARSERS = {"GBA": gba, "GB": gb, "SNES": snes, "MD": md, "PCE": pce, "NES": nes}


def identify(family, rom, **kw):
    info = FAMILY_PARSERS[family](rom, **kw) if kw else FAMILY_PARSERS[family](rom)
    info["family"] = family
    info["sha256"] = sha256(rom)
    info["rom_size"] = len(rom)
    return info


def game_key(platform, rom_sha256):
    """セーブやステートをまとめる単位。同じソフトの別カートリッジでも ROM が同じなら同じキーになる。"""
    return f"{platform}-{rom_sha256[:16]}"

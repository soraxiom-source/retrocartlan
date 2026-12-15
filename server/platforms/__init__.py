"""
対象機種の定義。

海外版 (SNES / GENESIS / TG16) は「同じハード系統 (family)」として共通処理を使い、
表示名・地域だけを変える。ここに書いた状態 (verified など) は実機での確認結果をそのまま反映すること。
推測で verified=True にしてはいけない。
"""

from dataclasses import dataclass, field


@dataclass(frozen=True)
class Core:
    id: str            # クライアントが使うコア ID (例: mgba)
    name: str          # 表示名
    nro: str           # RetroCart LAN の再生用 NRO 名 (sdmc:/switch/retrocartlan/cores/<nro>.nro)
    retroarch: str     # RetroArch で使う場合のコア NRO 名 (外部起動の予備手段)
    license: str
    savestate: bool = True
    rewind: bool = True
    external: bool = False   # True: Switch NROではなくサーバー側(Mac)で起動


@dataclass(frozen=True)
class Platform:
    id: str                 # GBA / GB / GBC / FC / SFC / SNES / MD / GENESIS / PCE / TG16 / SGX
    family: str             # 同じハード系統。カートリッジの読み方・セーブ形式はこの単位で共通
    name: str
    region: str             # JP / US / EU / ANY
    rom_ext: str
    save_ext: str
    cores: tuple            # 優先順。先頭が既定
    # 実機確認の状態 (README / SUPPORTED_PLATFORMS.md と同じ内容にする)
    read_verified: bool = False     # 吸い出しアプリ (retrofreak-app) で実機読み出し確認済み
    write_verified: bool = False    # 同じく実機書き戻し確認済み
    lan_verified: bool = False      # RetroCart LAN の全経路 (読み出し→Switch で起動) を実機で確認済み
    notes: str = ""


CORES = {
    "mgba": Core("mgba", "mGBA", "rcl_mgba", "mgba_libretro_libnx", "MPL-2.0"),
    "gambatte": Core("gambatte", "Gambatte", "rcl_gambatte", "gambatte_libretro_libnx", "GPL-2.0"),
    "fceumm": Core("fceumm", "FCEUmm", "rcl_fceumm", "fceumm_libretro_libnx", "GPL-2.0"),
    "nestopia": Core("nestopia", "Nestopia UE", "rcl_nestopia", "nestopia_libretro_libnx", "GPL-2.0"),
    "snes9x": Core("snes9x", "Snes9x", "rcl_snes9x", "snes9x_libretro_libnx", "Snes9x License (非商用)"),
    "genesis_plus_gx": Core("genesis_plus_gx", "Genesis Plus GX", "rcl_gpgx", "genesis_plus_gx_libretro_libnx",
                            "Genesis Plus GX License (非商用)"),
    "pce_fast": Core("pce_fast", "Beetle PCE Fast", "rcl_pce_fast", "mednafen_pce_fast_libretro_libnx", "GPL-2.0"),
    "supergrafx": Core("supergrafx", "Beetle SuperGrafx", "rcl_supergrafx", "mednafen_supergrafx_libretro_libnx",
                       "GPL-2.0"),
    "melonds": Core("melonds", "melonDS", "rcl_melonds", "melondsds_libretro_libnx", "GPL-3.0"),
    # 3DS は Switch 上の libretro コアではなく、当面 Mac の Azahar で起動する。
    # nro が空ならクライアントは「サーバー側で起動する機種」として扱う。
    "azahar": Core("azahar", "Azahar (Mac)", "", "", "GPL-3.0", external=True),
}

PLATFORMS = {p.id: p for p in [
    Platform("GBA", "GBA", "ゲームボーイアドバンス", "ANY", ".gba", ".sav", ("mgba",),
             read_verified=True, write_verified=True,
             notes="読み出し・Flash 1M 書き戻しは retrofreak-app で実機確認済み。RetroCart LAN 経由は未検証。"),
    Platform("GB", "GB", "ゲームボーイ", "ANY", ".gb", ".sav", ("gambatte", "mgba"),
             read_verified=True, write_verified=True,
             notes="読み出し・MBC1/MBC3 書き戻しは retrofreak-app で実機確認済み。RetroCart LAN 経由は未検証。"),
    Platform("GBC", "GB", "ゲームボーイカラー", "ANY", ".gbc", ".sav", ("gambatte", "mgba"),
             read_verified=True, write_verified=True,
             notes="読み出し・MBC3 書き戻しは retrofreak-app で実機確認済み。RetroCart LAN 経由は未検証。"),
    Platform("FC", "NES", "ファミリーコンピュータ", "JP", ".nes", ".sav", ("fceumm", "nestopia"),
             notes="マッパーをカセットから判定できないため、マッパー番号の指定が必要。"),
    Platform("SFC", "SNES", "スーパーファミコン", "JP", ".sfc", ".srm", ("snes9x",)),
    Platform("SNES", "SNES", "Super Nintendo Entertainment System", "US", ".sfc", ".srm", ("snes9x",),
             notes="SFC と同じ処理。カートリッジ形状の違いは変換アダプター側の問題。"),
    Platform("MD", "MD", "メガドライブ", "JP", ".md", ".srm", ("genesis_plus_gx",)),
    Platform("GENESIS", "MD", "Genesis", "US", ".md", ".srm", ("genesis_plus_gx",), notes="MD と同じ処理。"),
    Platform("PCE", "PCE", "PCエンジン", "JP", ".pce", "", ("pce_fast", "supergrafx"),
             notes="HuCARD にはセーブ用メモリが無い (天の声などのバックアップは本体側)。"),
    Platform("TG16", "PCE", "TurboGrafx-16", "US", ".pce", "", ("pce_fast", "supergrafx"),
             notes="ビット順の反転を自動で直す。"),
    Platform("SGX", "PCE", "PCエンジン スーパーグラフィックス", "JP", ".pce", "", ("supergrafx",),
             notes="HuCARD として読む。SGX 専用ソフトかどうかは ROM の SHA-256 一覧 (sgx_titles.json) か手動指定で判定。"),
    Platform("NDS", "NDS", "ニンテンドーDS", "ANY", ".nds", ".sav", ("melonds",),
             notes="3DS LL の専用リーダーから家庭内LANへ転送。GodMode9は使用しない。"),
    Platform("3DS", "3DS", "ニンテンドー3DS", "ANY", ".cxi", ".sav", ("azahar",),
             notes="3DS LL の専用リーダーが作る復号済みCXIをMacのAzaharで起動する。"),
]}

# アダプターのカートリッジ種別 (rfdump.CART_TYPES) → 既定の機種
CART_TYPE_TO_FAMILY = {1: "SNES", 2: "MD", 3: "NES", 5: "GB", 6: "GBA", 8: "PCE"}
FAMILY_DEFAULT = {"GBA": "GBA", "GB": "GB", "NES": "FC", "SNES": "SFC", "MD": "MD", "PCE": "PCE",
                  "NDS": "NDS", "3DS": "3DS"}


def get(pid):
    return PLATFORMS[pid.upper()]


def cores_for(pid):
    return [CORES[c] for c in get(pid).cores]


def to_json(p):
    return {
        "id": p.id, "family": p.family, "name": p.name, "region": p.region,
        "rom_ext": p.rom_ext, "save_ext": p.save_ext,
        "cores": [{"id": c.id, "name": c.name, "nro": c.nro, "retroarch": c.retroarch, "license": c.license,
                   "savestate": c.savestate, "rewind": c.rewind, "external": c.external} for c in cores_for(p.id)],
        "read_verified": p.read_verified, "write_verified": p.write_verified, "lan_verified": p.lan_verified, "notes": p.notes,
    }

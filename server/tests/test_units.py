import hashlib

import pytest

from server import platforms
from server.cache.romcache import RomCache
from server.cartridges import identify
from server.devices.mock import synth_rom
from server.saves.store import Conflict, SaveStore
from server.savestates.store import StateError, StateStore, compatible


def test_thirteen_platforms():
    ids = set(platforms.PLATFORMS)
    assert ids == {"GB", "GBC", "GBA", "FC", "SFC", "SNES", "MD", "GENESIS", "PCE", "TG16", "SGX",
                   "NDS", "3DS"}
    for p in platforms.PLATFORMS.values():
        assert p.cores, p.id
        assert not p.lan_verified, "LAN 経由の実機確認が済むまで True にしない"
        for c in platforms.cores_for(p.id):
            assert c.external or c.nro.startswith("rcl_")
    # 海外版は同じ系統
    assert platforms.get("SNES").family == platforms.get("SFC").family
    assert platforms.get("GENESIS").family == platforms.get("MD").family
    assert platforms.get("TG16").family == platforms.get("PCE").family == platforms.get("SGX").family


@pytest.mark.parametrize("family,kw,expect", [
    ("GBA", {}, "GBA"), ("GB", {}, "GB"), ("GB", {"region": "CGB"}, "GBC"),
    ("SNES", {}, "SFC"), ("SNES", {"region": "US"}, "SNES"),
    ("MD", {}, "MD"), ("MD", {"region": "US"}, "GENESIS"),
    ("NES", {}, "FC"), ("PCE", {}, "PCE"),
])
def test_identify(family, kw, expect):
    rom = synth_rom(family, title="HELLO", **kw)
    info = identify.identify(family, rom)
    assert info["platform"] == expect
    assert info["sha256"] == hashlib.sha256(rom).hexdigest()


def test_identify_gba_header():
    info = identify.identify("GBA", synth_rom("GBA", title="RCLAN TEST", code="RCLT"))
    assert info["title"] == "RCLAN TEST" and info["code"] == "RCLT" and info["header_ok"]


def test_pce_tg16_and_sgx(tmp_path, monkeypatch):
    rom = synth_rom("PCE")
    assert identify.identify("PCE", rom, tg16=True)["platform"] == "TG16"
    f = tmp_path / "sgx.json"
    f.write_text('{"%s": "SGX TEST"}' % hashlib.sha256(rom).hexdigest())
    monkeypatch.setattr(identify, "SGX_LIST", f)
    assert identify.identify("PCE", rom)["platform"] == "SGX"


def test_romcache_ram_and_tmpfile(tmp_path):
    c = RomCache(tmp_path, ram_limit=1000)
    small = c.put(0, 1, b"a" * 10, "GBA", ".gba")
    assert small.data and small.path is None
    big = c.put(1, 1, b"b" * 5000, "GBA", ".gba")
    assert big.path.exists() and big.read() == b"b" * 5000
    assert (big.path.stat().st_mode & 0o777) == 0o600
    assert c.get(1, session=2) is None          # 差し替え後のセッションでは使えない
    c.drop(1)
    assert not list(tmp_path.glob("rom-*"))
    (tmp_path / "rom-left-over.gba").write_bytes(b"x")   # 異常終了の残り
    assert RomCache(tmp_path, 1000).cleanup_tmp() == 0 and not list(tmp_path.glob("rom-*"))


def test_save_generations_and_conflict(tmp_path):
    s = SaveStore(tmp_path, keep_generations=4)
    s.upsert_game("G", platform="GBA")
    cart = s.add("G", b"\1" * 16, "cart")
    assert cart["original"]
    assert s.add("G", b"\1" * 16, "cart")["id"] == cart["id"]   # 同じ中身は増やさない
    a = s.upload("G", b"\2" * 16, "switch-a", cart["sha256"], cart["id"])
    # 端末 B が古い親のまま送る → 衝突
    with pytest.raises(Conflict):
        s.upload("G", b"\3" * 16, "switch-b", cart["sha256"], cart["id"])
    b = s.upload("G", b"\3" * 16, "switch-a", cart["sha256"], a["id"])
    assert s.data("G", b["id"]) == b"\3" * 16
    for i in range(10):
        s.add("G", bytes([10 + i]) * 16, "client")
    gens = s.generations("G")
    assert len(gens) <= 5 and any(g["original"] for g in gens)   # 最初のカートリッジのセーブは消さない


def test_states(tmp_path):
    st = StateStore(tmp_path)
    meta = {"rom_sha256": "r", "emulator": "RetroCartLAN", "core": "mgba", "core_version": "0.10", "state_format": "libretro-1"}
    for slot in ["1", "2", "10", "auto", "quick"]:
        st.put("G", slot, b"state" + slot.encode(), meta)
    assert len(st.list("G", include_auto=False)) == 4
    data, m = st.get("G", "10")
    assert data == b"state10" and compatible(m, "r", "mgba", "0.10", "libretro-1")
    assert not compatible(m, "r", "mgba", "0.11", "libretro-1")
    st.rename("G", "1", "ボス前")
    assert st.meta("G", "1")["name"] == "ボス前"
    with pytest.raises(StateError):
        st.put("G", "../x", b"1", meta)
    with pytest.raises(StateError):
        st.put("G", "3", b"1", {"core": "mgba"})
    assert st.delete("G", "2") and st.meta("G", "2") is None


def test_catalog_lookup(tmp_path):
    from server.cartridges.catalog import Catalog, hashes, thumb_name
    rom = b"\x01\x02" * 100
    h = hashes("GBA", rom)
    dat = ('game (\n\tname "Test Game (Japan)"\n\tregion "Japan"\n'
           f'\trom ( name "Test Game (Japan).gba" size {h["size"]} crc {h["crc32"]} md5 00 sha1 {h["sha1"]} serial "ABCJ" )\n)\n')
    local = '{"Test Game (Japan)": {"languages": ["Ja"], "localName": "テストゲーム"}}'
    c = Catalog(tmp_path)
    c._fetch = lambda url, timeout=30: (dat if url.endswith(".dat") else local).encode()
    assert c.lookup("GBA", sha1=h["sha1"]) == "Test Game (Japan)"
    assert c.lookup("GBA", crc32=h["crc32"], size=h["size"]) == "Test Game (Japan)"
    assert c.lookup("GBA", sha1="0" * 40) is None
    assert c.local_name("GBA", "Test Game (Japan)") == "テストゲーム"
    c2 = Catalog(tmp_path, enabled=False)          # 保存したデータベースはオフラインでも使える
    assert c2.lookup("GBA", sha1=h["sha1"]) == "Test Game (Japan)"
    nes = b"NES\x1a" + bytes(12) + rom
    assert hashes("FC", nes)["crc32"] == h["crc32"]      # iNES ヘッダは除いて照合
    assert thumb_name("A: B/C?") == "A_ B_C_"


def test_catalog_serial(tmp_path):
    from server.cartridges.catalog import Catalog
    dat = ('game (\n\tname "Game (Japan)"\n\tserial "ABCJ"\n\trom ( name "a.gba" size 4 crc 00000001 md5 0 sha1 ' + "1" * 40 + ' serial "ABCJ" )\n)\n'
           'game (\n\tname "Game (USA)"\n\tserial "ABCE"\n\trom ( name "b.gba" size 4 crc 00000002 md5 0 sha1 ' + "2" * 40 + ' serial "ABCE" )\n)\n'
           'game (\n\tname "MD Game (Japan)"\n\trom ( name "c.md" size 4 crc 00000003 md5 0 sha1 ' + "3" * 40 + ' serial "T-48073-00" )\n)\n')
    c = Catalog(tmp_path)
    c._fetch = lambda url, timeout=30: dat.encode() if url.endswith(".dat") else b"{}"
    assert c.lookup_serial("GBA", "ABCJ", "J") == "Game (Japan)"
    assert c.lookup_serial("GBA", "ZZZZ") is None
    assert c.lookup_serial("MD", "GM T-48073 -00", "J") == "MD Game (Japan)"
    assert len(c.cover_id("GBA", "Game (Japan)")) == 16


def test_sma4_japanese_names():
    import pytest
    from pathlib import Path
    from server.extras import sma4
    src = Path.home() / "Desktop/RetroFreak-Dumps/SUPER MARIOD (AX4J).sav"
    if not sma4.available() or not src.exists() or not sma4.library():
        pytest.skip("sma4-ecard / マリオ4 のセーブが無い")
    import sma4save
    save = bytearray(src.read_bytes())
    fname, label, card = sma4.library()[0]
    body = card[sma4save.BIN_HEADER:]
    off = sma4save.slots(save)[5][1]
    save[off:off + sma4save.CARD_SIZE] = body           # カードを受け取った後の状態を作る
    sid = body[0]
    for base in (0, 0x10000):
        o = base + sma4save.NAME_BASE + sma4save.NAME_LEN * (sid - 1)
        save[o:o + 5] = b"\x10\x11\x12\x13\xff"            # 読めない名前
    out = sma4.japanese_names(bytes(save))
    assert out is not None
    for base in [b for b in (0, 0x10000) if save[b:b + 6] == b"SMA4MW"]:
        o = base + sma4save.NAME_BASE + sma4save.NAME_LEN * (sid - 1)
        assert sma4save.decode_name_jp(out[o:o + sma4save.NAME_LEN]) == label.split("  ", 1)[1].replace("-", "ー")
        _, stored, calc = sma4save.check_sector(bytearray(out), base)
        assert stored == calc
    assert sma4.japanese_names(out) is None             # 2 回目は変えない

"""
RetroFreakReader → rfdump → 模擬 USB 装置 の経路のテスト (実機は使わない)。
rfdump (retrofreak-app) が見つからない環境では飛ばす。
"""

import random

import pytest

from server.devices.mock import synth_rom

from .rf_sim import RfSim

try:
    from server.devices.retrofreak import RetroFreakReader
    RetroFreakReader()
    HAVE_RFDUMP = True
except Exception:
    HAVE_RFDUMP = False

pytestmark = pytest.mark.skipif(not HAVE_RFDUMP, reason="rfdump が無い")

READ_ONLY_CMDS = {0x01, 0x04, 0x05, 0x06, 0x1F, 0x20}


def gba_with_sram(size=0x100000):
    rom = bytearray(synth_rom("GBA", title="SIM GBA", code="SIMG", size=size, seed=3))
    rom[0x2000:0x2006] = b"SRAM_V"
    return bytes(rom)


def reader(sim):
    return RetroFreakReader(transport_factory=lambda: sim)


def test_poll_and_probe():
    sim = RfSim(6, gba_with_sram(), random.randbytes(0x8000))
    r = reader(sim)
    st = r.poll()
    assert st[0].present and st[0].family == "GBA" and r.connected()
    info = r.probe(0)
    assert info.title == "SIM GBA" and info.code == "SIMG"
    assert set(sim.commands) <= READ_ONLY_CMDS


def test_no_cart():
    r = reader(RfSim(0))
    assert not r.poll()[0].present


def test_read_rom_and_save_send_only_read_commands():
    rom, sav = gba_with_sram(), random.randbytes(0x8000)
    sim = RfSim(6, rom, sav)
    r = reader(sim)
    got, meta = r.read_rom(0)
    assert got == rom and meta["verified"]
    opts = r.save_options("GBA", got)
    assert opts == {"save_type": "sram"}
    data, desc = r.read_save(0, opts)
    assert data == sav
    assert set(sim.commands) <= READ_ONLY_CMDS, "読み出しで書き込みコマンドを送ってはいけない"


def test_write_save_backup_and_verify(tmp_path):
    rom, sav = gba_with_sram(), bytes(0x8000)
    sim = RfSim(6, rom, sav)
    r = reader(sim)
    new = random.randbytes(0x8000)
    res = r.write_save(0, new, tmp_path, confirm=lambda s: True, options={"save_type": "sram"})
    assert res["verified"] and bytes(sim.save) == new
    assert any(p.read_bytes() == sav for p in tmp_path.iterdir())   # 書く前のバックアップ


def test_write_save_cancel(tmp_path):
    sim = RfSim(6, gba_with_sram(), bytes(0x8000))
    r = reader(sim)
    from server.devices.base import DeviceError
    with pytest.raises(DeviceError):
        r.write_save(0, b"\1" * 0x8000, tmp_path, confirm=lambda s: False, options={"save_type": "sram"})
    assert bytes(sim.save) == bytes(0x8000)

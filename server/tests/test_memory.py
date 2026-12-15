"""メモリビューアのテスト。偽の mGBA (RCL-MEM を話す TCP サーバー) にエメラルド風のメモリを置いて確かめる。"""

import socket
import struct
import threading
import time

import pytest
from fastapi.testclient import TestClient

from server.api.app import create_app
from server.auth import Auth
from server.config import Config
from server.memory.games import detect
from server.memory.games.gen3_text import encode
from server.memory.games.pokemon_gen3 import (_encrypt, _ORDERS, edit_mon, find_party, is_valid_mon, parse_mon)
from server.memory.service import MemoryService

PARTY = 0x020244EC
SB1, SB2, SB_PTRS = 0x02025A00, 0x02024C00, 0x03005D8C
OTID = (54321 << 16) | 12345
NAME_PIKA = encode("ピカチュウ", 10)
NAME_MAME = encode("まめ", 7)


def make_mon(pid, species=25, level=12, ivs=(31, 30, 29, 28, 27, 26), evs=(1, 2, 3, 4, 5, 6), moves=(84, 45, 0, 0)):
    raw = bytearray(100)
    struct.pack_into("<II", raw, 0, pid, OTID)
    raw[8:18] = NAME_PIKA
    raw[18] = 1
    raw[20:27] = NAME_MAME
    g = struct.pack("<HHIBBH", species, 0, 1000, 0, 70, 0)
    a = struct.pack("<4H4B", *moves, 30, 35, 0, 0)
    e = bytes(evs) + bytes(6)
    iv = sum(v << (5 * i) for i, v in enumerate(ivs))
    m = struct.pack("<BBHII", 0, 0, 0, iv, 0)
    raw[84] = level
    struct.pack_into("<7H", raw, 86, 30, 35, 20, 18, 25, 19, 17)
    return _encrypt(bytes(raw), {"G": g, "A": a, "E": e, "M": m})


class FakeMgba:
    """RCL-MEM を話す偽物。メモリは {アドレス: bytearray} の 2 つの領域。"""

    def __init__(self, game_code="BPEJ"):
        self.ewram = bytearray(0x40000)
        self.iwram = bytearray(0x8000)
        self.game_code = game_code
        self.srv = socket.socket()
        self.srv.bind(("127.0.0.1", 0))
        self.srv.listen()
        self.port = self.srv.getsockname()[1]
        threading.Thread(target=self._serve, daemon=True).start()

    def region(self, addr):
        if 0x02000000 <= addr < 0x02040000:
            return self.ewram, addr - 0x02000000
        if 0x03000000 <= addr < 0x03008000:
            return self.iwram, addr - 0x03000000
        raise ValueError(hex(addr))

    def poke(self, addr, data):
        mem, off = self.region(addr)
        mem[off:off + len(data)] = data

    def _serve(self):
        while True:
            try:
                c, _ = self.srv.accept()
            except OSError:
                return
            threading.Thread(target=self._client, args=(c,), daemon=True).start()

    def _client(self, c):
        f = c.makefile("rwb")
        for line in f:
            parts = line.decode().split()
            if parts[0] == "HELLO":
                out = f"OK rclmem 1 gba {self.game_code} POKEMON EMER"
            elif parts[0] == "R":
                mem, off = self.region(int(parts[1], 16))
                out = "OK " + mem[off:off + int(parts[2])].hex().upper()
            elif parts[0] == "W":
                self.poke(int(parts[1], 16), bytes.fromhex(parts[2]))
                out = "OK"
            else:
                out = "ERR ?"
            f.write((out + "\n").encode())
            f.flush()

    def close(self):
        self.srv.close()


@pytest.fixture
def fake():
    f = FakeMgba()
    f.poke(PARTY - 3, bytes([2]))                                 # 手持ちの数
    f.poke(PARTY, make_mon(0x12345678) + make_mon(0x0BADF00D, level=30))
    f.poke(PARTY + 600, make_mon(0x55AA55AA, level=5))          # 戦闘の相手
    f.poke(SB_PTRS, struct.pack("<II", SB1, SB2))
    f.poke(SB1, struct.pack("<hhbb", 10, 7, 0, 9))
    f.poke(SB2, NAME_MAME + bytes([0xFF, 1, 0]) + struct.pack("<I", OTID))
    yield f
    f.close()


def test_mon_roundtrip_and_edit():
    raw = make_mon(0x12345678)
    m = parse_mon(raw)
    assert m["nickname"] == "ピカチュウ" and m["ot_name"] == "まめ"
    assert m["ivs"] == {"hp": 31, "atk": 30, "def": 29, "spe": 28, "spa": 27, "spd": 26}
    assert m["evs"]["spd"] == 6 and m["level"] == 12 and m["nature"] == "おとなしい" and m["tid"] == 12345
    assert [x["id"] for x in m["moves"]] == [84, 45]
    new = edit_mon(raw, "iv_spe", 0)
    assert is_valid_mon(new) and parse_mon(new)["ivs"]["spe"] == 0 and parse_mon(new)["ivs"]["hp"] == 31
    assert parse_mon(edit_mon(raw, "move3", 99))["moves"][2]["id"] == 99
    assert parse_mon(edit_mon(raw, "level", 50))["level"] == 50
    bad = bytearray(raw)
    bad[40] ^= 1
    assert not is_valid_mon(bytes(bad))                          # チェックサムが合わなければ捨てる


def test_every_substructure_order():
    for pid in range(24):
        raw = make_mon(pid * 25 + 0x01000000 // 25 * 25 + 24 + pid)
        assert is_valid_mon(raw)
    assert len(set(_ORDERS)) == 24


def test_find_party_uses_count_byte(fake):
    # 本物より手前に、数が合わない偽物を置いても本物を選ぶ
    fake.poke(0x02010000, make_mon(0x11111111) * 3)
    assert find_party(bytes(fake.ewram)) + 0x02000000 == PARTY


def test_service_snapshot_and_write(fake, tmp_path):
    cfg = Config(tmp_path, {"memory": {"write_enabled": True, "poll_interval": 0.05}})
    msvc = MemoryService(cfg)
    events = []
    msvc.listeners.append(events.append)
    st = msvc.connect("rclmem", host="127.0.0.1", port=fake.port)
    assert st["game"]["id"] == "pokemon_gen3" and "エメラルド" in st["game"]["name"]
    snap = msvc.poll_once()
    assert [m["level"] for m in snap["party"]] == [12, 30]
    assert [m["level"] for m in snap["enemy"]] == [5]
    assert snap["player"] == {"name": "まめ", "gender": "女の子", "tid": 12345, "sid": 54321,
                              "map_group": 0, "map_num": 9, "x": 10, "y": 7}
    msvc.write_field("enemy:0", "iv_hp", 0)
    assert parse_mon(bytes(fake.ewram[PARTY + 600 - 0x02000000:][:100]))["ivs"]["hp"] == 0
    fake.poke(SB1, struct.pack("<hh", 11, 7))                    # 1 歩動く
    deadline = time.time() + 2
    while time.time() < deadline and not any(
            e.get("event") == "memory_snapshot" and e["snapshot"]["player"]["x"] == 11 for e in events):
        time.sleep(0.02)
    assert any(e.get("event") == "memory_snapshot" and e["snapshot"]["player"]["x"] == 11 for e in events)
    msvc.disconnect()


def test_detect_unknown_game():
    assert detect({"system": "gba", "game_code": "AMKJ"}) is None
    assert detect({"system": "gba", "game_code": "BPEJ"}).name.endswith("(日本版)")


def test_api(env, fake):
    cfg, dev, svc = env
    auth = Auth(cfg.data_dir, required=True)
    c = TestClient(create_app(svc, auth, cfg, mock=dev))
    assert c.get("/api/v1/memory/status").status_code == 401
    h = {"X-RCLAN-Token": c.post("/api/v1/pair", json={"pin": auth.pin}).json()["token"]}
    assert "メモリビューア" in c.get("/memory").text
    r = c.post("/api/v1/memory/connect", json={"adapter": "rclmem", "host": "127.0.0.1", "port": fake.port}, headers=h)
    assert r.status_code == 200, r.text
    snap = c.get("/api/v1/memory/snapshot", headers=h).json()["snapshot"]
    assert snap["party"][0]["nickname"] == "ピカチュウ"
    r = c.get(f"/api/v1/memory/read?addr={PARTY:08X}&len=4", headers=h).json()
    assert r["hex"] == "78563412"
    # 書き換えは初期状態では無効
    r = c.post("/api/v1/memory/edit", json={"target": "party:0", "field": "level", "value": 99}, headers=h)
    assert r.status_code == 403 and r.json()["error"] == "memory_write_disabled"
    assert c.post("/api/v1/memory/write", json={"addr": "02000000", "data": "00"}, headers=h).status_code == 403
    with c.websocket_connect(f"/api/v1/memory/events?token={h['X-RCLAN-Token']}") as ws:
        assert ws.receive_json()["event"] == "memory_status"
    r = c.post("/api/v1/memory/connect", json={"adapter": "rclmem", "host": "127.0.0.1", "port": 1}, headers=h)
    assert r.status_code == 503
    c.post("/api/v1/memory/disconnect", headers=h)

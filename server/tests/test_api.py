"""HTTP API のテスト (Switch クライアントが使う順番どおり)。"""

import hashlib
import json
import time
from unittest.mock import Mock

from fastapi.testclient import TestClient

from server.api.app import create_app
from server.auth import Auth
from server.service import CartService

from .conftest import gba_cart


def make(env):
    cfg, dev, svc = env
    auth = Auth(cfg.data_dir, required=True)
    app = create_app(svc, auth, cfg, mock=dev)
    return TestClient(app), auth, cfg, dev, svc


def pair(c, auth):
    r = c.post("/api/v1/pair", json={"pin": auth.pin, "name": "Switch"})
    assert r.status_code == 200
    return {"X-RCLAN-Token": r.json()["token"]}


def test_auth_and_pairing(env):
    c, auth, *_ = make(env)
    assert c.get("/api/v1/info").json()["service"] == "retrocartlan"
    assert c.get("/api/v1/status").status_code == 401
    assert c.post("/api/v1/pair", json={"pin": "000000" if auth.pin != "000000" else "111111"}).status_code == 403
    pin = auth.pin
    h = pair(c, auth)
    assert auth.pin != pin                                   # 使った PIN は無効
    assert c.get("/api/v1/status", headers=h).status_code == 200
    assert "ペアリング番号" in c.get("/").text


def test_lan_only(env):
    from server.auth import is_lan
    assert is_lan("192.168.1.5") and is_lan("10.0.0.2") and is_lan("127.0.0.1") and is_lan("::ffff:192.168.0.9")
    assert not is_lan("8.8.8.8")


def test_switch_flow(env):
    c, auth, cfg, dev, svc = make(env)
    h = pair(c, auth)
    c.post("/api/v1/mock/slots/0/insert", headers=h, json={"family": "GBA", "title": "API TEST"})
    s = c.get("/api/v1/slots/0", headers=h).json()
    assert s["present"] and s["info"]["title"] == "API TEST"
    job = c.post("/api/v1/slots/0/prepare", headers=h, json={}).json()
    for _ in range(200):
        j = c.get(f"/api/v1/jobs/{job['id']}", headers=h).json()
        if j["state"] != "running":
            break
        time.sleep(0.02)
    assert j["state"] == "done", j
    session, key = j["result"]["session"], j["result"]["game_key"]
    rom = c.get(f"/api/v1/slots/0/rom?session={session}", headers=h)
    assert hashlib.sha256(rom.content).hexdigest() == rom.headers["X-RCLAN-SHA256"]
    l = c.post("/api/v1/slots/0/launch", headers=h, json={"session": session}).json()
    sv = c.get(f"/api/v1/games/{key}/saves/{l['save']['id']}", headers=h)
    assert sv.headers["X-RCLAN-SHA256"] == hashlib.sha256(sv.content).hexdigest()

    # ステートセーブ
    meta = {"rom_sha256": l["rom"]["sha256"], "emulator": "RetroCartLAN", "core": "mgba", "core_version": "0.10.3",
            "state_format": "libretro-1", "save_base_sha256": l["save_base_sha256"]}
    r = c.put(f"/api/v1/games/{key}/states/1", headers={**h, "X-RCLAN-Meta": json.dumps(meta)}, content=b"STATE")
    assert r.status_code == 200, r.text
    png = b"\x89PNG\r\n\x1a\n" + b"0" * 20
    assert c.put(f"/api/v1/games/{key}/states/1/screenshot", headers=h, content=png).status_code == 200
    lst = c.get(f"/api/v1/games/{key}/states", headers=h,
                params={"rom_sha256": meta["rom_sha256"], "core": "mgba", "core_version": "0.10.3",
                        "state_format": "libretro-1"}).json()
    assert lst[0]["compatible"] and lst[0]["has_screenshot"]
    assert c.get(f"/api/v1/games/{key}/states/1", headers=h).content == b"STATE"

    # ハートビート中にカートリッジを抜く
    assert c.post("/api/v1/slots/0/heartbeat", headers=h, json={"session": session}).json()["same_cart"]
    c.post("/api/v1/mock/slots/0/remove", headers=h)
    hb = c.post("/api/v1/slots/0/heartbeat", headers=h, json={"session": session}).json()
    assert hb["cart_removed"]

    # 終了: セーブを送る (SHA-256 付き)
    data = b"\x99" * 0x8000
    up = c.post(f"/api/v1/games/{key}/saves", headers={**h, "X-RCLAN-Base": l["save_base_sha256"],
                                                       "X-RCLAN-Parent": l["save"]["id"],
                                                       "X-RCLAN-SHA256": hashlib.sha256(data).hexdigest()}, content=data)
    assert up.status_code == 200 and up.json()["source"] == "client"
    bad = c.post(f"/api/v1/games/{key}/saves", headers={**h, "X-RCLAN-SHA256": "00" * 32}, content=data)
    assert bad.status_code == 400
    c.post("/api/v1/slots/0/release", headers=h, json={"play_seconds": 60})
    assert c.get(f"/api/v1/games/{key}", headers=h).json()["play_seconds"] == 60

    # カートリッジが無いので書き戻しは拒否、ROM も取れない
    cfg.values["writeback"]["enabled"] = True
    wb = c.post("/api/v1/slots/0/writeback", headers=h, json={"game_key": key, "save_id": up.json()["id"], "confirm": True})
    assert wb.status_code == 409 and wb.json()["error"] == "no_cart"
    assert c.get(f"/api/v1/slots/0/rom?session={session}", headers=h).status_code == 409


def test_websocket_events(env):
    c, auth, cfg, dev, svc = make(env)
    h = pair(c, auth)
    with c.websocket_connect(f"/api/v1/events?token={h['X-RCLAN-Token']}") as ws:
        assert ws.receive_json()["event"] == "hello"
        c.post("/api/v1/mock/slots/0/insert", headers=h, json={"family": "GB"})
        kinds = [ws.receive_json()["event"] for _ in range(2)]
        assert "cart_inserted" in kinds


def test_3ds_reader_stream_upload(env, tmp_path, monkeypatch):
    c, auth, cfg, dev, svc = make(env)
    h = pair(c, auth)
    # 最小の復号済みCXI風テストデータ。市販ROMや暗号鍵は使わない。
    rom = bytearray(0x4000)
    rom[0x100:0x104] = b"NCCH"
    rom[0x118:0x120] = bytes.fromhex("0011223344556677")
    sha = hashlib.sha256(rom).hexdigest()
    r = c.put("/api/v1/readers/rom", headers={**h, "X-RCLAN-Platform": "3DS",
                                               "X-RCLAN-Title": "RCLAN 3DS TEST",
                                               "X-RCLAN-SHA256": sha}, content=bytes(rom))
    assert r.status_code == 200, r.text
    game = r.json()["game"]
    assert game["platform"] == "3DS" and game["rom_available"]
    key = game["key"]
    got = c.get(f"/api/v1/games/{key}/rom", headers=h)
    assert got.content == rom and got.headers["X-RCLAN-SHA256"] == sha
    launch = c.post(f"/api/v1/games/{key}/launch", headers=h).json()
    assert launch["core"] == "azahar" and launch["rom"]["cached_on_server"]

    bundle = tmp_path / "Azahar.app"
    binary = bundle / "Contents" / "MacOS" / "azahar"
    binary.parent.mkdir(parents=True)
    binary.touch(mode=0o700)
    cfg.values["host_launch"]["azahar"] = str(binary)
    open_app = Mock()
    monkeypatch.setattr("server.service.sys.platform", "darwin")
    monkeypatch.setattr("server.service.subprocess.run", open_app)
    host = c.post(f"/api/v1/games/{key}/launch-host", headers=h)
    assert host.status_code == 200, host.text
    assert open_app.call_args.args[0] == ["/usr/bin/open", "-a", str(bundle), str(svc.received_rom(key)["path"])]

    bad = c.put("/api/v1/readers/rom", headers={**h, "X-RCLAN-Platform": "3DS",
                                                 "X-RCLAN-SHA256": "00" * 32}, content=bytes(rom))
    assert bad.status_code == 400 and bad.json()["error"] == "checksum"


def test_nds_reader_stream_upload_and_host_missing(env):
    c, auth, cfg, dev, svc = make(env)
    h = pair(c, auth)
    rom = bytearray(0x2000)
    rom[:12] = b"RCLAN DS    "
    rom[0x0c:0x10] = b"ARCE"
    rom[0x14] = 0
    r = c.put("/api/v1/readers/rom", headers={**h, "X-RCLAN-Platform": "NDS",
                                               "X-RCLAN-Title": "RCLAN DS TEST"}, content=bytes(rom))
    assert r.status_code == 200, r.text
    key = r.json()["game"]["key"]
    launch = c.post(f"/api/v1/games/{key}/launch", headers=h).json()
    assert launch["core"] == "melonds" and launch["rom"]["cached_on_server"]
    host = c.post(f"/api/v1/games/{key}/launch-host", headers=h)
    assert host.status_code == 409 and host.json()["error"] == "emulator_missing"

    fake = bytearray(0x2000)
    rejected = c.put("/api/v1/readers/rom", headers={**h, "X-RCLAN-Platform": "NDS"}, content=bytes(fake))
    assert rejected.status_code == 400 and rejected.json()["error"] == "bad_rom"


def test_reader_roms_survive_server_restart(env):
    c, auth, cfg, dev, svc = make(env)
    headers = pair(c, auth)
    nds = bytearray(0x2000)
    nds[0x0c:0x10] = b"ARCE"
    cxi = bytearray(0x4000)
    cxi[0x100:0x104] = b"NCCH"
    saved = {}
    for platform, rom in (("NDS", bytes(nds)), ("3DS", bytes(cxi))):
        result = c.put("/api/v1/readers/rom", headers={**headers, "X-RCLAN-Platform": platform}, content=rom)
        assert result.status_code == 200, result.text
        saved[result.json()["game"]["key"]] = rom

    partial = svc.received_dir / "upload-interrupted.part"
    partial.write_bytes(b"incomplete")
    svc.stop()
    restarted = CartService(cfg, dev)
    c = TestClient(create_app(restarted, Auth(cfg.data_dir), cfg, mock=dev))
    assert not partial.exists()
    games = c.get("/api/v1/games", headers=headers).json()
    assert {g["key"] for g in games if g["rom_available"]} == set(saved)
    for key, rom in saved.items():
        assert c.get(f"/api/v1/games/{key}/rom", headers=headers).content == rom
        assert c.post(f"/api/v1/games/{key}/launch", headers=headers).json()["rom"]["cached_on_server"]


def test_ecards(env, tmp_path):
    c, auth, cfg, dev, svc = make(env)
    h = pair(c, auth)
    d = tmp_path / "cards" / "SMA4"
    d.mkdir(parents=True)
    (d / "stage001.bin").write_bytes(b"\1" * 2112)
    (d / "broken.bin").write_bytes(b"\1" * 100)
    cfg.values["ecards"] = {"dirs": [str(tmp_path / "cards")]}
    lst = [e for e in c.get("/api/v1/ecards", headers=h).json() if e["folder"] == "SMA4"]
    assert [e["name"] for e in lst] == ["stage001"]
    r = c.get(f"/api/v1/ecards/{lst[0]['id']}", headers=h)
    assert r.content == b"\1" * 2112
    assert c.get("/api/v1/ecards/0000000000000000", headers=h).status_code == 404


def test_ecard_pin(env, tmp_path):
    """Mac の画面で選んだカードが Switch の一覧のいちばん上に出る"""
    c, auth, cfg, dev, svc = make(env)
    h = pair(c, auth)
    d = tmp_path / "cards" / "SMA4"
    d.mkdir(parents=True)
    (d / "a.bin").write_bytes(b"\1" * 2112)
    (d / "b.bin").write_bytes(b"\2" * 2112)
    cfg.values["ecards"] = {"dirs": [str(tmp_path / "cards")]}
    lst = [e for e in c.get("/api/v1/ecards", headers=h).json() if e["folder"] == "SMA4"]
    target = lst[1]["id"]
    assert c.post("/api/v1/ecards/pin", json={"id": target}, headers=h).json() == {"pinned": target}
    top = c.get("/api/v1/ecards", headers=h).json()[0]
    assert top["id"] == target and top["pinned"] and top["name"].startswith("★ Mac で選んだ: ")
    assert c.get(f"/api/v1/ecards/{target}", headers=h).content == b"\2" * 2112
    assert c.post("/api/v1/ecards/pin", json={"id": "0000000000000000"}, headers=h).status_code == 404
    assert c.post("/api/v1/ecards/pin", json={"id": ""}, headers=h).json() == {"pinned": None}
    assert not any(e.get("pinned") for e in c.get("/api/v1/ecards", headers=h).json())
    assert c.post("/api/v1/ecards/pin", json={"id": target}).status_code == 401


def test_push(env, tmp_path):
    """Mac から送ったバトルチップ・e カードを Switch が /api/v1/push で受け取る"""
    c, auth, cfg, dev, svc = make(env)
    h = pair(c, auth)
    assert c.get("/api/v1/push").status_code == 401
    p0 = c.get("/api/v1/push", headers=h).json()
    assert p0["kind"] == ""
    p1 = c.post("/api/v1/push/chip", json={"flavor": 6, "chip": 123, "name": "BusterUp"}, headers=h).json()
    assert p1["seq"] == p0["seq"] + 1 and p1["kind"] == "chip" and (p1["flavor"], p1["chip"]) == (6, 123)
    assert c.get("/api/v1/push", headers=h).json() == p1
    assert c.post("/api/v1/push/chip", json={"flavor": 3, "chip": 1}, headers=h).status_code == 400
    assert c.post("/api/v1/push/chip", json={"flavor": 5, "chip": 70000}, headers=h).status_code == 400
    assert c.post("/api/v1/push/chip", json={"flavor": "x"}, headers=h).status_code == 400
    assert c.post("/api/v1/push/chip", json={"flavor": 5, "chip": 0}, headers=h).json()["chip"] == 0
    d = tmp_path / "cards" / "SMA4"
    d.mkdir(parents=True)
    (d / "a.bin").write_bytes(b"\1" * 2112)
    cfg.values["ecards"] = {"dirs": [str(tmp_path / "cards")]}
    cid = [e for e in c.get("/api/v1/ecards", headers=h).json() if e["folder"] == "SMA4"][0]["id"]
    p2 = c.post("/api/v1/push/ecard", json={"id": cid}, headers=h).json()
    assert p2["kind"] == "ecard" and p2["ecard"] == cid and p2["name"] == "a"
    assert c.get("/api/v1/ecards", headers=h).json()[0]["pinned"]
    assert c.post("/api/v1/push/ecard", json={"id": "nope"}, headers=h).status_code == 404

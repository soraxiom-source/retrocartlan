"""モック装置を使った、サーバー全体の流れのテスト (起動 → セーブ → 書き戻し、異常系)。"""

import hashlib

import pytest

from server.service import SafetyError

from .conftest import gba_cart, wait_job


def prepared(svc, dev, slot=0, cart=None):
    dev.insert(slot, cart or gba_cart())
    svc.poll_once(block=True)
    job = wait_job(svc, svc.prepare(slot))
    assert job.state == "done", job.error
    return job.result


def test_no_cart_no_launch(env):
    cfg, dev, svc = env
    svc.poll_once(block=True)
    with pytest.raises(SafetyError) as e:
        svc.prepare(0)
    assert e.value.code == "no_cart"


def test_insert_detect_and_info(env):
    cfg, dev, svc = env
    dev.insert(1, gba_cart(title="SLOT TWO"))
    svc.poll_once(block=True)
    s = svc.slot_detail(1)
    assert s["present"] and s["family"] == "GBA" and s["info"]["title"] == "SLOT TWO"
    assert not svc.slot_detail(0)["present"]


def test_full_flow(env):
    cfg, dev, svc = env
    r = prepared(svc, dev)
    key = r["game_key"]
    assert r["platform"]["id"] == "GBA" and r["save"]["source"] == "cart"
    e = svc.rom(0, r["session"])
    assert e.read() == dev.slots[0].rom and e.sha256 == hashlib.sha256(dev.slots[0].rom).hexdigest()

    l = svc.launch(0, r["session"], "c1", "Switch", core="mgba")
    assert l["core"] == "mgba" and l["save_reason"] == "cart"
    base = l["save_base_sha256"]
    # ゲーム中に通常セーブ → 終了時にアップロード
    new = b"\x22" * 0x8000
    up = svc.upload_save(key, new, "Switch", base, l["save"]["id"])
    svc.release(0, "c1", play_seconds=125)
    assert svc.saves.game(key)["play_seconds"] == 125
    assert svc.cache.get(0) is None   # ゲーム終了後に ROM を消す

    # 次の起動では Switch のセーブで続きから
    r2 = wait_job(svc, svc.prepare(0)).result
    l2 = svc.launch(0, r2["session"], "c1", "Switch")
    assert l2["save"]["id"] == up["id"] and l2["save_reason"] == "continue_client"

    # 書き戻しは初期状態で無効
    with pytest.raises(SafetyError) as ex:
        svc.writeback(0, key, up["id"], "c1", confirm=True)
    assert ex.value.code == "writeback_disabled"
    cfg.values["writeback"]["enabled"] = True
    with pytest.raises(SafetyError) as ex:
        svc.writeback(0, key, up["id"], "c1", confirm=True)
    assert ex.value.code == "confirm_first_time"
    dry = svc.writeback(0, key, up["id"], "c1", confirm=False, first_time_ok=True)
    assert dry["dry_run"] and dev.slots[0].save == bytearray(b"\x11" * 0x8000)
    res = svc.writeback(0, key, up["id"], "c1", confirm=True, first_time_ok=True)
    assert res["verified"] and bytes(dev.slots[0].save) == new
    assert svc.saves.get(key, up["id"])["synced_to_cart"]
    assert list(svc.saves.backup_dir(key).iterdir())          # 装置側のバックアップ
    assert svc.saves.game(key)["writeback_confirmed"]


def test_stale_save_is_refused(env):
    """Switch で遊んだ後、GBA 実機で遊んでカートリッジのセーブが新しくなった場合は上書きしない。"""
    cfg, dev, svc = env
    cfg.values["writeback"]["enabled"] = True
    r = prepared(svc, dev)
    key = r["game_key"]
    l = svc.launch(0, r["session"], "c1", "Switch")
    up = svc.upload_save(key, b"\x33" * 0x8000, "Switch", l["save_base_sha256"], l["save"]["id"])
    dev.slots[0].save[:] = b"\x44" * 0x8000      # GBA SP で遊んだ
    with pytest.raises(SafetyError) as ex:
        svc.writeback(0, key, up["id"], "c1", confirm=True, first_time_ok=True)
    assert ex.value.code == "stale"
    assert bytes(dev.slots[0].save) == b"\x44" * 0x8000
    # 次の起動ではカートリッジ側を使う
    r2 = wait_job(svc, svc.prepare(0)).result
    assert svc.launch(0, r2["session"], "c1", "Switch")["save_reason"] == "cart_newer"


def test_state_origin_needs_confirm(env):
    cfg, dev, svc = env
    cfg.values["writeback"]["enabled"] = True
    r = prepared(svc, dev)
    key = r["game_key"]
    l = svc.launch(0, r["session"], "c1", "Switch")
    up = svc.upload_save(key, b"\x55" * 0x8000, "Switch", l["save_base_sha256"], l["save"]["id"], loaded_state="3")
    with pytest.raises(SafetyError) as ex:
        svc.writeback(0, key, up["id"], "c1", confirm=True, first_time_ok=True)
    assert ex.value.code == "confirm_state_origin"
    assert svc.writeback(0, key, up["id"], "c1", confirm=True, first_time_ok=True, state_origin_ok=True)["verified"]


def test_cart_swap_requires_reverify(env):
    cfg, dev, svc = env
    cfg.values["writeback"]["enabled"] = True
    r = prepared(svc, dev)
    key = r["game_key"]
    l = svc.launch(0, r["session"], "c1", "Switch")
    up = svc.upload_save(key, b"\x66" * 0x8000, "Switch", l["save_base_sha256"], l["save"]["id"])
    # 抜いて別のカートリッジを挿す
    dev.remove(0)
    svc.poll_once(block=True)
    hb = svc.heartbeat(0, "c1", r["session"])
    assert hb["cart_removed"] and not hb["present"]
    dev.insert(0, gba_cart(title="OTHER GAME", seed=9))
    svc.poll_once(block=True)
    with pytest.raises(SafetyError) as ex:
        svc.writeback(0, key, up["id"], "c1", confirm=True, first_time_ok=True)
    assert ex.value.code == "need_reverify"
    assert bytes(dev.slots[0].save) == b"\x11" * 0x8000
    # 古いセッション番号では ROM を取れない
    with pytest.raises(SafetyError):
        svc.rom(0, r["session"])


def test_untested_platform_write_disabled(env):
    from server.devices.mock import MockCart, synth_rom
    cfg, dev, svc = env
    cfg.values["writeback"]["enabled"] = True
    r = prepared(svc, dev, cart=MockCart("SNES", synth_rom("SNES"), save=b"\0" * 0x2000))
    assert r["platform"]["id"] == "SFC"
    l = svc.launch(0, r["session"], "c1", "Switch")
    up = svc.upload_save(r["game_key"], b"\1" * 0x2000, "Switch", l["save_base_sha256"], l["save"]["id"])
    with pytest.raises(SafetyError) as ex:
        svc.writeback(0, r["game_key"], up["id"], "c1", confirm=True, first_time_ok=True)
    assert ex.value.code == "untested_platform"


def test_write_verify_failure_keeps_cart(env):
    cfg, dev, svc = env
    cfg.values["writeback"]["enabled"] = True
    r = prepared(svc, dev)
    l = svc.launch(0, r["session"], "c1", "Switch")
    up = svc.upload_save(r["game_key"], b"\x77" * 0x8000, "Switch", l["save_base_sha256"], l["save"]["id"])
    dev.faults.add("write_verify")
    from server.devices.base import DeviceError
    with pytest.raises(DeviceError):
        svc.writeback(0, r["game_key"], up["id"], "c1", confirm=True, first_time_ok=True)
    assert bytes(dev.slots[0].save) == b"\x11" * 0x8000
    assert not svc.saves.get(r["game_key"], up["id"])["synced_to_cart"]


def test_removed_during_read(env):
    cfg, dev, svc = env
    dev.read_delay = 0.5
    dev.insert(0, gba_cart())
    svc.poll_once(block=True)
    job = svc.prepare(0)
    import time
    time.sleep(0.1)
    dev.remove(0)
    wait_job(svc, job)
    assert job.state == "error"
    assert svc.cache.get(0) is None


def test_lease_blocks_other_client(env):
    cfg, dev, svc = env
    r = prepared(svc, dev)
    svc.launch(0, r["session"], "c1", "Switch A")
    with pytest.raises(SafetyError) as ex:
        svc.launch(0, r["session"], "c2", "Switch B")
    assert ex.value.code == "busy"


def test_unstable_rom(env):
    cfg, dev, svc = env
    dev.insert(0, gba_cart())
    svc.poll_once(block=True)
    dev.faults.add("rom_unstable")
    job = wait_job(svc, svc.prepare(0))
    assert job.state == "error" and "一致しません" in job.error["message"]


def test_quick_prepare_skips_rom_read(env):
    """端末が ROM を持っていれば、2 回目は ROM を読まずに起動できる。書き戻しの前には ROM の照合を求める。"""
    cfg, dev, svc = env
    cfg.values["writeback"]["enabled"] = True
    r = prepared(svc, dev)
    key = r["game_key"]
    svc.release(0, "c1")
    dev.read_delay = 5.0          # ROM を読むと時間切れになるようにしておく
    job = wait_job(svc, svc.prepare(0, {"quick_key": key}), timeout=3)
    assert job.state == "done" and job.result["quick"] and job.result["rom_sha256"] == r["rom_sha256"]
    l = svc.launch(0, job.result["session"], "c1", "Switch")
    assert l["rom"]["sha256"] == r["rom_sha256"] and not l["rom"]["cached_on_server"]
    up = svc.upload_save(key, b"\x12" * 0x8000, "Switch", l["save_base_sha256"], l["save"]["id"])
    with pytest.raises(SafetyError) as ex:
        svc.writeback(0, key, up["id"], "c1", confirm=True, first_time_ok=True)
    assert ex.value.code == "need_reverify"


def test_quick_prepare_refuses_other_cart(env):
    cfg, dev, svc = env
    r = prepared(svc, dev)
    dev.remove(0)
    svc.poll_once(block=True)
    dev.insert(0, gba_cart(title="OTHER", seed=5))
    svc.poll_once(block=True)
    job = wait_job(svc, svc.prepare(0, {"quick_key": r["game_key"]}))
    assert job.state == "done" and not job.result["quick"] and job.result["game_key"] != r["game_key"]


def test_launch_from_rom_list(env):
    cfg, dev, svc = env
    r = prepared(svc, dev)
    dev.remove(0)
    svc.poll_once(block=True)
    l = svc.launch_game(r["game_key"])
    assert l["rom"]["sha256"] == r["rom_sha256"] and l["save"]["source"] == "cart"


def test_register_imported_rom(env):
    cfg, dev, svc = env
    import hashlib
    sha = hashlib.sha256(b"homebrew").hexdigest()
    g = svc.register_game("GBA", sha, 8, "MY HOMEBREW")
    assert g["key"].startswith("GBA-") and g["source"] == "import"
    l = svc.launch_game(g["key"])
    assert l["save"] is None and l["save_reason"] == "none"
    up = svc.upload_save(g["key"], b"\1" * 16, "Switch", None, None)
    assert svc.launch_game(g["key"])["save"]["id"] == up["id"]
    with pytest.raises(SafetyError):
        svc.register_game("GBA", "xyz", 1)


def test_broken_header_is_refused(env):
    from server.devices.mock import MockCart, synth_rom
    cfg, dev, svc = env
    rom = bytearray(synth_rom("GBA"))
    rom[0xA0:0xB0] = bytes(range(16))   # 読み誤りでヘッダが壊れた想定
    dev.insert(0, MockCart("GBA", bytes(rom)))
    svc.poll_once(block=True)
    job = wait_job(svc, svc.prepare(0))
    assert job.state == "error" and job.error["code"] == "bad_rom"
    assert svc.cache.get(0) is None


def test_reader_ds_cart_save(env, tmp_path):
    import hashlib
    cfg, dev, svc = env
    rom = bytearray(0x1000)
    rom[0x0C:0x10] = b"ABCJ"
    part = svc.received_dir / "upload-test.part"
    part.write_bytes(bytes(rom))
    g = svc.register_received_rom(part, "NDS", hashlib.sha256(bytes(rom)).hexdigest(), len(rom))
    assert g["code"] == "ABCJ"
    gen = svc.register_cart_save(g["key"], b"\x42" * 512)
    assert gen["source"] == "cart" and gen["synced_to_cart"]
    l = svc.launch_game(g["key"])
    assert l["save"]["id"] == gen["id"] and l["save_reason"] == "cart"
    with pytest.raises(SafetyError):
        svc.register_cart_save(g["key"], b"")

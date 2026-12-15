"""
カートリッジサーバーの中心部分 (HTTP には依存しない)。

- 装置の定期確認 (抜き差しの検出) と「カートリッジ セッション」の管理
    スロットごとに、カートリッジが抜かれる・種類が変わるたびに session 番号を 1 増やす。
    ROM キャッシュ・起動・書き戻しはすべて session 番号に結び付け、取り違えを防ぐ。
- ROM 読み出しなど時間のかかる処理はジョブにして進捗を返す
- プレイ中の端末の占有 (lease) と、セーブ書き戻しの安全確認
"""

import hashlib
import logging
import os
import subprocess
import sys
import threading
import time
import uuid
from dataclasses import asdict
from pathlib import Path

from . import platforms
from .cache.romcache import RomCache
from .cartridges import identify
from .cartridges.catalog import Catalog, hashes as rom_hashes
from .devices.base import DeviceError, NotSupported
from .saves.store import Conflict, SaveStore, read_json, write_json
from .savestates.store import StateStore

log = logging.getLogger("rclan")


class SafetyError(Exception):
    """書き戻しなどを安全のため拒否した。code はクライアントが画面を出し分けるための識別子。"""

    def __init__(self, code, msg, **detail):
        super().__init__(msg)
        self.code, self.detail = code, detail


class Job:
    def __init__(self, kind, slot):
        self.id = uuid.uuid4().hex[:12]
        self.kind, self.slot = kind, slot
        self.state = "running"      # running / done / error / cancelled
        self.done = self.total = 0
        self.message = ""
        self.result = None
        self.error = None
        self.cancel = False
        self.started = time.time()

    def to_json(self):
        return {"id": self.id, "kind": self.kind, "slot": self.slot, "state": self.state, "done": self.done,
                "total": self.total, "progress": (self.done / self.total) if self.total else 0.0,
                "message": self.message, "result": self.result, "error": self.error}


class Slot:
    def __init__(self, n):
        self.n = n
        self.present = False
        self.family = ""
        self.session = 0
        self.info = None          # CartInfo (dict)
        self.info_error = None
        self.game_key = None      # ROM を読んだ後に決まる
        self.quick = False        # ROM を読まずにヘッダの一致だけで準備した (書き戻しの前には ROM の照合が要る)
        self.lease = None         # {"client", "name", "expires", "game_key", "session", "cart_removed"}

    def to_json(self):
        return {"slot": self.n, "present": self.present, "family": self.family, "session": self.session,
                "info": self.info, "info_error": self.info_error, "game_key": self.game_key,
                "lease": {k: v for k, v in self.lease.items() if k != "expires"} if self.lease else None}


def _fingerprint(info):
    return f"{info.get('family')}|{info.get('platform')}|{info.get('title')}|{info.get('code')}|{info.get('rom_size')}"


class CartService:
    def __init__(self, config, device):
        self.cfg = config
        self.dev = device
        self.dev_lock = threading.RLock()
        self.slots = [Slot(i) for i in range(device.capabilities.slots)]
        self.cache = RomCache(config.tmp_dir, int(config.get("cache", "ram_limit_mb", default=48)) * 1024 * 1024)
        self.saves = SaveStore(config.games_dir, config.get("saves", "keep_generations", default=30))
        self.states = StateStore(config.games_dir)
        self.jobs = {}
        self.listeners = []
        self._stop = threading.Event()
        self._poller = None
        self.fp_file = config.data_dir / "fingerprints.json"
        self.device_connected = False
        self.catalog = Catalog(config.data_dir, enabled=config.get("catalog", default=True))
        # LANリーダーから受け取ったROMは、スロットの一時キャッシュと別に保管する。
        self.received_dir = config.data_dir / "reader-roms"
        self.received_dir.mkdir(mode=0o700, parents=True, exist_ok=True)
        self._cleanup_received()

    # ---------------------------------------------------------------- イベント
    def emit(self, kind, **data):
        ev = {"event": kind, "time": time.time(), **data}
        for cb in list(self.listeners):
            try:
                cb(ev)
            except Exception:
                log.exception("listener")

    # ---------------------------------------------------------------- 定期確認
    def start(self):
        self._poller = threading.Thread(target=self._poll_loop, name="rclan-poll", daemon=True)
        self._poller.start()

    def stop(self):
        self._stop.set()
        if self._poller:
            self._poller.join(timeout=5)
        self.cache.clear()

    def _cleanup_received(self):
        """異常終了で残った未完了のアップロードを片づける。"""
        for p in self.received_dir.glob("upload-*.part"):
            p.unlink(missing_ok=True)
        for p in self.received_dir.glob("upload-*.json"):
            p.unlink(missing_ok=True)

    def _poll_loop(self):
        while not self._stop.is_set():
            try:
                self.poll_once()
            except Exception:
                log.exception("poll")
            self._expire_leases()
            self._stop.wait(float(self.cfg.get("poll_interval", default=2.0)))

    def poll_once(self, block=False):
        """装置へ軽い問い合わせをして、抜き差しを反映する。装置を使用中なら飛ばす。"""
        if not self.dev_lock.acquire(blocking=block):
            return False
        try:
            states = self.dev.poll()
            connected = self.dev.connected()
        except Exception as e:
            log.debug("poll failed: %s", e)
            states, connected = [], False
        finally:
            self.dev_lock.release()
        if connected != self.device_connected:
            self.device_connected = connected
            self.emit("device", connected=connected)
        by_slot = {s.slot: s for s in states}
        for slot in self.slots:
            st = by_slot.get(slot.n)
            present = bool(st and st.present)
            family = st.family if st and present else ""
            if present != slot.present or family != slot.family:
                self._cart_changed(slot, present, family)
        return True

    def _cart_changed(self, slot, present, family):
        was = slot.present
        slot.present, slot.family = present, family
        slot.session += 1
        slot.info = slot.info_error = slot.game_key = None
        slot.quick = False
        self.cache.drop(slot.n)
        if slot.lease and was:
            slot.lease["cart_removed"] = True   # プレイ中の端末に、次のハートビートで知らせる
        self.emit("cart_removed" if was and not present else "cart_inserted" if present else "cart_changed",
                  slot=slot.n, session=slot.session, family=family)
        if present:
            self.refresh_info(slot.n)

    def refresh_info(self, n):
        """ヘッダを読み直す (手動の再読み込みにも使う)。"""
        slot = self.slots[n]
        if not slot.present:
            return slot.to_json()
        try:
            with self.dev_lock:
                info = asdict(self.dev.probe(n))
            slot.info, slot.info_error = info, None
            known = read_json(self.fp_file, {}).get(_fingerprint(info))
            if known and self.saves.game(known):
                info["known_game"] = self._game_summary(known)
            else:
                self._preview(slot, info)
        except (DeviceError, NotSupported) as e:
            slot.info, slot.info_error = None, str(e)
        self.emit("cart_info", slot=n, session=slot.session)
        return slot.to_json()

    def _preview(self, slot, info):
        """ROM を読む前に、ヘッダのゲームコードで正式名と画像を引く (GBA・MD)。画像の取得は裏で行う"""
        pf = info.get("platform") or ""
        if pf not in ("GBA", "MD") or not info.get("code"):
            return
        region = "J" if pf == "GBA" and info["code"].endswith("J") else info.get("extra", {}).get("region", "")
        try:
            name = self.catalog.lookup_serial(pf, info["code"], region)
        except Exception:
            log.exception("catalog")
            return
        if not name:
            return
        local = self.catalog.local_name(pf, name)
        cid = self.catalog.cover_id(pf, name)
        info["catalog"] = {"name": name, "local_name": local, "title_display": local or name, "cover_id": cid,
                           "has_cover": self.catalog.cover_file(pf, name, fetch=False) is not None}
        session = slot.session

        def fetch():
            if self.catalog.cover_file(pf, name) and slot.session == session and slot.info is info:
                info["catalog"]["has_cover"] = True
                self.emit("cart_info", slot=slot.n, session=session)
        threading.Thread(target=fetch, name="rclan-cover", daemon=True).start()

    def reload(self, n):
        """手動再読み込み: 定期確認をすぐ行い、ヘッダを読み直す。"""
        self.poll_once(block=True)
        return self.refresh_info(n)

    # ---------------------------------------------------------------- 状態
    def status(self):
        return {"device": {**self.dev.device_info(), "connected": self.device_connected,
                           "capabilities": asdict(self.dev.capabilities)},
                "slots": [s.to_json() for s in self.slots], "cache": self.cache.stats(),
                "received": self.received_summary()}

    def received_summary(self):
        """3DS LL から届いた ROM の数と、いちばん新しいもの (Switch の画面でお知らせするため)"""
        files = sorted(self.received_dir.glob("rom-*.*"), key=lambda p: p.stat().st_mtime, reverse=True)
        latest = None
        if files:
            sha = files[0].stem[4:]
            for g in self.saves.list_games():
                if g.get("rom_sha256") == sha:
                    latest = {"key": g["key"], "platform": g.get("platform"), "time": files[0].stat().st_mtime,
                              "title": self._game_summary(g["key"])["title_display"]}
                    break
        return {"count": len(files), "latest": latest}

    def enrich(self, key):
        """No-Intro の正式なタイトルとパッケージ画像を付ける (初回だけインターネットから取得)"""
        g = self.saves.game(key)
        if not g or not (g.get("sha1") or g.get("crc32") or g.get("code")):
            return g
        if not g.get("official_title"):
            name = self.catalog.lookup(g["platform"], g.get("sha1"), g.get("crc32"), g.get("body_size") or g.get("rom_size"))
            if not name and g.get("platform") in ("NDS", "3DS", "GBA", "MD") and g.get("code"):
                name = self.catalog.lookup_serial(g["platform"], g["code"])
            if name:
                g = self.saves.upsert_game(key, official_title=name)
        if g.get("official_title") and not g.get("local_title"):
            ln = self.catalog.local_name(g["platform"], g["official_title"])
            if ln:
                g = self.saves.upsert_game(key, local_title=ln)
        if g.get("official_title"):
            if self.catalog.cover_file(g["platform"], g["official_title"]):
                g = self.saves.upsert_game(key, cover_id=self.catalog.cover_id(g["platform"], g["official_title"]))
        self.emit("game_info", game_key=key)
        return g

    def enrich_async(self, key):
        threading.Thread(target=self.enrich, args=(key,), name="rclan-catalog", daemon=True).start()

    def cover_path(self, key):
        """手で置いた games/<key>/cover.png を優先し、無ければ正式名の画像"""
        p = self.saves.game_dir(key) / "cover.png"
        if p.exists():
            return p
        g = self.saves.game(key) or {}
        if g.get("official_title"):
            return self.catalog.cover_file(g["platform"], g["official_title"], fetch=False)
        return None

    def _game_summary(self, key):
        g = self.saves.game(key) or {}
        g = {**g, "title_display": g.get("title_custom") or g.get("local_title") or g.get("official_title") or g.get("title") or "",
             "has_cover": bool(g and self.cover_path(key))}
        latest = self.saves.latest(key)
        states = self.states.list(key)
        return {**g, "has_save": latest is not None, "latest_save": latest,
                "rom_available": self._received_entry(g) is not None,
                "unsynced": bool(latest and not latest.get("synced_to_cart")),
                "states": len([s for s in states if s["slot"] != "auto"]),
                "has_auto_state": any(s["slot"] == "auto" for s in states)}

    def slot_detail(self, n):
        s = self.slots[n]
        d = s.to_json()
        if s.game_key:
            d["game"] = self._game_summary(s.game_key)
        return d

    # ---------------------------------------------------------------- ジョブ
    def _run_job(self, job, fn):
        def runner():
            try:
                job.result = fn(job)
                job.state = "done"
            except Exception as e:
                job.state = "cancelled" if job.cancel else "error"
                job.error = getattr(e, "code", None) and {"code": e.code, "message": str(e)} or {"message": str(e)}
                if not isinstance(e, (DeviceError, SafetyError, Conflict)):
                    log.exception("job %s", job.kind)
            self.emit("job", job=job.to_json())
        self.jobs[job.id] = job
        threading.Thread(target=runner, name=f"rclan-{job.kind}", daemon=True).start()
        return job

    def _require_present(self, n, session=None):
        if not 0 <= n < len(self.slots):
            raise SafetyError("bad_slot", "スロット番号が正しくありません")
        s = self.slots[n]
        if not s.present:
            raise SafetyError("no_cart", "カートリッジが挿さっていません。実物のカートリッジを挿してください。")
        if session is not None and int(session) != s.session:
            raise SafetyError("cart_changed", "カートリッジが差し替えられました。もう一度読み込んでください。")
        return s

    def prepare(self, n, options=None):
        """ROM とセーブを読み、起動できる状態にする (ジョブ)。"""
        slot = self._require_present(n)
        job = Job("prepare", n)
        session = slot.session

        def work(job):
            def prog(done, total):
                job.done, job.total = done, total
                job.message = f"ROM 読み込み {done // 1024}/{total // 1024} KB"
                self.emit("progress", job=job.id, slot=n, done=done, total=total)

            def check_session():
                if slot.session != session:
                    raise SafetyError("cart_changed", "読み込み中にカートリッジが抜かれました")

            with self.dev_lock:
                check_session()
                # 取り違え防止: 読む直前にヘッダを読み直し、表示中の情報と比べる
                now = asdict(self.dev.probe(n))
                if slot.info and _fingerprint(now) != _fingerprint(slot.info):
                    slot.info = now
                    raise SafetyError("cart_changed", "カートリッジが差し替えられています。画面を更新してから起動してください。")
                entry = self.cache.get(n, session)
                quick = None
                qkey = (options or {}).get("quick_key")
                if entry is None and qkey:
                    quick = self._quick_game(now, qkey)
                if quick:
                    # 端末が同じ ROM を持っているので、USB で ROM 全体を読むのを省く (セーブは毎回カートリッジから読む)
                    pf = platforms.get(quick["platform"])
                    key = qkey
                    rom_sha, rom_size, rom_for_save = quick["rom_sha256"], quick["rom_size"], None
                    slot.quick = True
                elif entry is None:
                    job.message = "ROM を読み込んでいます"
                    rom, meta = self.dev.read_rom(n, prog, options, cancel=lambda: job.cancel)
                    check_session()
                    kw = {"tg16": True} if slot.family == "PCE" and meta.get("system") == "TG16" else {}
                    ident = identify.identify(slot.family, rom, **kw)
                    if slot.family in ("GBA", "GB") and not ident.get("header_ok"):
                        # 2 回読んで一致しても、ヘッダが壊れていれば正しく読めていない (挿し込みが浅い、形の合わないカートリッジなど)
                        raise SafetyError("bad_rom", "ROM を正しく読めませんでした (ヘッダが壊れています)。"
                                          "カートリッジを奥まで挿し直すか、端子を掃除してからやり直してください。")
                    pf = self._platform_for(slot.family, ident, now, options)
                    entry = self.cache.put(n, session, rom, pf.id, pf.rom_ext, {**meta, "ident": ident})
                    rom_for_save = rom
                else:
                    rom_for_save = entry.read()
                if not quick:
                    pf = platforms.get(entry.platform)
                    key = identify.game_key(pf.id, entry.sha256)
                    rom_sha, rom_size = entry.sha256, entry.size
                    slot.quick = False
                    if rom_for_save is not None:
                        h = rom_hashes(pf.id, rom_for_save)
                        self.saves.upsert_game(key, crc32=h["crc32"], sha1=h["sha1"], body_size=h["size"])
                title = (now.get("title") or (entry.meta.get("ident", {}).get("title") if entry else "") or pf.name)
                self.saves.upsert_game(key, platform=pf.id, family=pf.family, title=title, code=now.get("code"),
                                       rom_sha256=rom_sha, rom_size=rom_size)
                fps = read_json(self.fp_file, {})
                fps[_fingerprint(now)] = key
                write_json(self.fp_file, fps)
                slot.game_key = key

                # 通常セーブをカートリッジから読む (これが「起動時点のカートリッジの中身」= base)
                save_gen = None
                if pf.save_ext:
                    job.message = "セーブを読み込んでいます"
                    sopts = dict(options or {})
                    sopts.pop("quick_key", None)
                    if rom_for_save is None:
                        sopts.update((self.saves.game(key) or {}).get("save_options") or {})
                        if slot.family == "GBA" and sopts.get("save_type") == "eeprom64k" and (now.get("code") or "")[:1] == "F":
                            sopts["save_type"] = "eeprom4k"   # 以前の記録の直し (ファミコンミニは 4Kbit)
                    else:
                        sopts.update(self._save_options(slot.family, rom_for_save))
                    if sopts.get("no_save"):
                        data = b""
                    else:
                        data, desc = self.dev.read_save(n, sopts)
                    check_session()
                    if data:
                        save_gen = self.saves.add(key, data, "cart", base_sha256=hashlib.sha256(data).hexdigest(),
                                                  ext=pf.save_ext, cart_session=session)
                        self.saves.upsert_game(key, save_options=sopts, cart_save_sha256=save_gen["sha256"])
            self.enrich_async(key)
            return {"game_key": key, "platform": platforms.to_json(pf), "rom_sha256": rom_sha,
                    "rom_size": rom_size, "session": session, "title": title, "quick": bool(quick),
                    "save": save_gen, "game": self._game_summary(key)}

        return self._run_job(job, work)

    # ヘッダだけで同じソフトだと判断してよい系統 (タイトルやコードが入っているもの)。FC と PCE はヘッダが無いので必ず全部読む
    QUICK_FAMILIES = ("GBA", "GB", "SNES", "MD")

    def _quick_game(self, header, key):
        """端末が持っている ROM (key) と、挿さっているカートリッジのヘッダが一致するか。一致すればゲームの記録を返す。"""
        if header.get("family") not in self.QUICK_FAMILIES or not header.get("title"):
            return None
        if read_json(self.fp_file, {}).get(_fingerprint(header)) != key:
            return None
        g = self.saves.game(key)
        return g if g and g.get("rom_sha256") else None

    def _platform_for(self, family, ident, header, options):
        o = options or {}
        if o.get("platform") and platforms.get(o["platform"]).family == family:
            return platforms.get(o["platform"])
        pid = ident.get("platform") or header.get("platform") or platforms.FAMILY_DEFAULT[family]
        pid = {"FC/NES": "FC"}.get(pid, pid)
        try:
            p = platforms.get(pid)
        except KeyError:
            p = platforms.get(platforms.FAMILY_DEFAULT[family])
        return p if p.family == family else platforms.get(platforms.FAMILY_DEFAULT[family])

    def _save_options(self, family, rom):
        fn = getattr(self.dev, "save_options", None)
        return fn(family, rom) if fn else {}

    def rom(self, n, session):
        s = self._require_present(n, session)
        e = self.cache.get(n, s.session)
        if e is None:
            raise SafetyError("not_prepared", "ROM がまだ読み込まれていません")
        return e

    # ---------------------------------------------------------------- 起動と占有
    def launch(self, n, session, client, client_name, core=None):
        """起動の受け付け。実物のカートリッジが挿さっていて ROM を読み終えている場合だけ許可する。"""
        s = self._require_present(n, session)
        e = self.cache.get(n, s.session)
        if (e is None and not s.quick) or not s.game_key:
            raise SafetyError("not_prepared", "先にカートリッジを読み込んでください")
        if s.lease and s.lease["client"] != client and s.lease["expires"] > time.time():
            raise SafetyError("busy", f"{s.lease['name']} がこのカートリッジで遊んでいます")
        g = self.saves.game(s.game_key)
        pf = platforms.get(e.platform if e else g["platform"])
        cores = [c.id for c in platforms.cores_for(pf.id)]
        core = core if core in cores else cores[0]
        s.lease = {"client": client, "name": client_name, "expires": time.time() + self.cfg["lease_timeout"],
                   "game_key": s.game_key, "session": s.session, "cart_removed": False, "started": time.time(),
                   "fingerprint": _fingerprint(s.info) if s.info else None}
        self.saves.upsert_game(s.game_key, last_played=time.strftime("%Y-%m-%dT%H:%M:%S%z"))
        self.emit("launch", slot=n, client=client_name, game_key=s.game_key)
        save, base, reason = self._choose_save(s.game_key)
        return {"game_key": s.game_key, "platform": platforms.to_json(pf), "core": core,
                "rom": {"sha256": e.sha256 if e else g["rom_sha256"], "size": e.size if e else g["rom_size"],
                        "ext": pf.rom_ext, "cached_on_server": e is not None},
                "save": save, "save_base_sha256": base, "save_reason": reason,
                "lease_timeout": self.cfg["lease_timeout"]}

    def _choose_save(self, key):
        """起動に使う通常セーブを選ぶ。戻り値: (世代, base = 今のカートリッジのセーブの SHA-256, 理由)

        - 前回 Switch で遊んだセーブ (未書き戻し) があり、カートリッジのセーブがその時から変わっていなければ、それで続ける
        - カートリッジのセーブが変わっていれば (GBA 実機などで遊んだ)、カートリッジのセーブを使う
        """
        cart = self.saves.latest(key, "cart")
        client = self.saves.latest(key, "client")
        if cart is None:
            return client, None, "no_cart_save" if client else "none"
        if client and not client.get("synced_to_cart"):
            if client.get("base_sha256") == cart["sha256"]:
                return client, cart["sha256"], "continue_client"
            return cart, cart["sha256"], "cart_newer"
        return cart, cart["sha256"], "cart"

    def register_game(self, platform, rom_sha256, rom_size, title="", code="", crc32=""):
        """手動で置いた ROM (おまけ機能) をゲームとして登録する。カートリッジが無いので書き戻しはできない。"""
        pf = platforms.get(platform)
        sha = str(rom_sha256).lower()
        if len(sha) != 64 or any(c not in "0123456789abcdef" for c in sha):
            raise SafetyError("bad_request", "rom_sha256 が正しくありません")
        key = identify.game_key(pf.id, sha)
        if not self.saves.game(key):
            self.saves.upsert_game(key, platform=pf.id, family=pf.family, title=str(title)[:64] or pf.name,
                                   code=str(code)[:8], rom_sha256=sha, rom_size=int(rom_size), source="import",
                                   crc32=str(crc32).upper()[:8] or None, body_size=int(rom_size))
            self.enrich_async(key)
        return self._game_summary(key)

    def register_received_rom(self, temp_path, platform, sha256, size, title="", code="", source="3ds-reader"):
        """LANリーダーがストリーム送信したROMをライブラリへ登録する。

        temp_path は同じファイルシステム上の0600ファイル。ここで最終名へ原子的に移動する。
        """
        pf = platforms.get(platform)
        if pf.id not in ("NDS", "3DS"):
            raise SafetyError("bad_platform", "3DS LL から受け取れるのはDS/3DSカートだけです")
        sha = str(sha256).lower()
        if len(sha) != 64 or any(c not in "0123456789abcdef" for c in sha):
            raise SafetyError("checksum", "ROMのSHA-256が正しくありません")
        p = self.received_dir / f"rom-{sha}{pf.rom_ext}"
        key = identify.game_key(pf.id, sha)
        if not code:
            code = self._received_code(temp_path, pf.id)
        self.saves.upsert_game(key, platform=pf.id, family=pf.family, title=str(title)[:128] or pf.name,
                               code=str(code)[:16], rom_sha256=sha, rom_size=int(size), source=source)
        os.chmod(temp_path, 0o600)
        os.replace(temp_path, p)
        # 正式名と画像のために照合値を計算する (DS は CRC/SHA-1、どちらもゲームコードでも引く)
        try:
            import zlib
            crc, h1 = 0, hashlib.sha1()
            with open(p, "rb") as f:
                for chunk in iter(lambda: f.read(1 << 20), b""):
                    crc = zlib.crc32(chunk, crc)
                    h1.update(chunk)
            self.saves.upsert_game(key, crc32=f"{crc:08X}", sha1=h1.hexdigest().upper(), body_size=int(size))
        except OSError:
            log.exception("hash")
        self.enrich_async(key)
        self.emit("rom_received", game_key=key, platform=pf.id, size=int(size), source=source)
        return self._game_summary(key)

    @staticmethod
    def _received_code(path, platform):
        """ヘッダからゲームコードを読む (DS: 0x0C の 4 文字、3DS の CXI: 0x150 の CTR-P-XXXX)"""
        try:
            with open(path, "rb") as f:
                head = f.read(0x200)
        except OSError:
            return ""
        raw = head[0x0C:0x10] if platform == "NDS" else head[0x150:0x160]
        return raw.split(b"\0")[0].decode("ascii", "replace").strip()

    def register_cart_save(self, key, data):
        """リーダーが読んだ DS カートリッジのセーブを「カートリッジ由来」の世代として記録する。
        これが base になるので、Switch で遊んだ後にカートリッジを別の機械で進めても上書きしない仕組みがそのまま働く。"""
        g = self.saves.game(key)
        if not g:
            raise SafetyError("unknown_game", "このゲームの記録がありません")
        if g.get("platform") != "NDS":
            raise SafetyError("bad_platform", "DS のゲームだけ受け取れます")
        if not data or len(data) > 1024 * 1024:
            raise SafetyError("bad_save", "セーブの大きさが正しくありません")
        sha = hashlib.sha256(data).hexdigest()
        gen = self.saves.add(key, data, "cart", base_sha256=sha, ext=".sav", note="3DS LL で読み込み")
        self.saves.upsert_game(key, cart_save_sha256=sha)
        self.emit("cart_save", game_key=key, size=len(data))
        return gen

    def _received_entry(self, game):
        platform = game.get("platform")
        sha = game.get("rom_sha256", "")
        if platform not in ("NDS", "3DS") or not isinstance(sha, str) or len(sha) != 64 or any(
            c not in "0123456789abcdef" for c in sha
        ):
            return None
        ext = platforms.get(platform).rom_ext
        path = self.received_dir / f"rom-{sha}{ext}"
        if not path.is_file():
            return None
        return {"path": path, "sha256": sha, "platform": platform, "ext": ext}

    def received_rom(self, key):
        e = self._received_entry(self.saves.game(key) or {})
        if not e:
            raise SafetyError("rom_unavailable", "受信したROMはありません。3DS LLからもう一度読み込んでください。")
        return e

    def launch_received_host(self, key):
        """Mac上のエミュレーターで、LAN受信済みROMを起動する。シェルは使わない。"""
        e = self.received_rom(key)
        if e["platform"] == "3DS":
            configured = self.cfg.get("host_launch", "azahar", default="")
            candidates = [configured] if configured else []
            candidates += ["/Applications/Azahar.app/Contents/MacOS/azahar",
                           str(Path.home() / "Applications/Azahar.app/Contents/MacOS/azahar")]
            name = "Azahar"
        elif e["platform"] == "NDS":
            configured = self.cfg.get("host_launch", "melonds", default="")
            candidates = [configured] if configured else []
            candidates += ["/Applications/melonDS.app/Contents/MacOS/melonDS",
                           str(Path.home() / "Applications/melonDS.app/Contents/MacOS/melonDS")]
            name = "melonDS"
        else:
            raise SafetyError("unsupported", "この機種はMac側起動に対応していません")
        exe = None
        for candidate in candidates:
            path = Path(candidate).expanduser()
            if e["platform"] == "3DS" and path.suffix == ".app":
                path = path / "Contents/MacOS/azahar"
            if path.is_file() and os.access(path, os.X_OK):
                exe = path
                break
        if not exe:
            raise SafetyError("emulator_missing", f"{name} がMacに見つかりません。先にインストールしてください。")
        pid = None
        try:
            bundle = exe.parents[2] if len(exe.parents) >= 3 and exe.parent.name == "MacOS" else None
            if (e["platform"] == "3DS" and sys.platform == "darwin" and bundle and
                    bundle.suffix == ".app" and exe.parents[1].name == "Contents"):
                subprocess.run(["/usr/bin/open", "-a", str(bundle), str(e["path"])],
                               stdin=subprocess.DEVNULL, capture_output=True, check=True, timeout=10)
            else:
                proc = subprocess.Popen([str(exe), str(e["path"])], stdin=subprocess.DEVNULL,
                                        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True)
                pid = proc.pid
        except (OSError, subprocess.SubprocessError) as exc:
            log.warning("Failed to open %s: %s", name, exc)
            raise SafetyError("emulator_launch_failed", f"{name} にゲームを渡せませんでした。") from exc
        self.emit("host_launch", game_key=key, platform=e["platform"], emulator=name)
        return {"started": True, "emulator": name, "pid": pid, "game_key": key}

    def launch_game(self, key):
        """ROM 一覧からの起動 (カートリッジ無し)。端末が持っている ROM で遊ぶ。セーブだけを返す。"""
        g = self.saves.game(key)
        if not g:
            raise SafetyError("unknown_game", "このゲームの記録がありません")
        pf = platforms.get(g["platform"])
        save, base, reason = self._choose_save(key)
        self.saves.upsert_game(key, last_played=time.strftime("%Y-%m-%dT%H:%M:%S%z"))
        rec = self._received_entry(g)
        return {"game_key": key, "platform": platforms.to_json(pf), "core": pf.cores[0],
                "rom": {"sha256": g["rom_sha256"], "size": g["rom_size"], "ext": pf.rom_ext,
                        "cached_on_server": rec is not None},
                "save": save, "save_base_sha256": base, "save_reason": reason, "title": g.get("title")}

    def heartbeat(self, n, client, session):
        s = self.slots[n]
        lease = s.lease if s.lease and s.lease["client"] == client else None
        if lease:
            lease["expires"] = time.time() + self.cfg["lease_timeout"]
        # 抜かれた後に同じソフトのカートリッジが挿し直されたか (ヘッダの一致で判断。ゲームの再開だけに使い、書き戻しには使わない)
        same_game = bool(lease and s.present and s.info and lease.get("fingerprint") == _fingerprint(s.info))
        return {"present": s.present, "session": s.session, "same_cart": s.present and s.session == int(session),
                # サーバーを再起動した後は占有の記録が無く、セッション番号も振り直しになる。そのときは
                # 「今カートリッジが挿さっていない」場合だけ抜かれたとみなす (再起動のたびにゲームを止めない)
                "cart_removed": (bool(lease["cart_removed"]) or s.session != int(session)) if lease else not s.present,
                "same_game_present": same_game, "lease": bool(lease)}

    def release(self, n, client, play_seconds=0):
        s = self.slots[n]
        if s.lease and s.lease["client"] == client:
            if s.lease.get("game_key") and play_seconds:
                self.saves.add_playtime(s.lease["game_key"], play_seconds)
            s.lease = None
        if self.cfg.get("cache", "drop_after_game", default=True):
            self.cache.drop(n)
        self.emit("release", slot=n)
        return {"ok": True}

    def _expire_leases(self):
        for s in self.slots:
            if s.lease and s.lease["expires"] < time.time():
                log.info("lease expired on slot %d", s.n)
                s.lease = None

    # ---------------------------------------------------------------- セーブの受け取りと書き戻し
    def upload_save(self, key, data, client, base_sha256, parent, loaded_state=None, force=False):
        if not self.saves.game(key):
            raise SafetyError("unknown_game", "このゲームの記録がありません")
        g = self.saves.game(key)
        ext = platforms.get(g["platform"]).save_ext or ".sav"
        gen = self.saves.upload(key, data, client, base_sha256, parent, force=force, ext=ext, loaded_state=loaded_state)
        # マリオ4 (日本版): 北米版のカードで入ったステージの名前を日本語にした世代を、次の起動用に足す
        from .extras import sma4
        if sma4.is_sma4(g) and self.cfg.get("sma4_japanese_names", default=True):
            fixed = sma4.japanese_names(data)
            if fixed:
                gen = self.saves.add(key, fixed, "client", base_sha256=base_sha256, parent=gen["id"], client=client,
                                     note="ステージ名を日本語に", ext=ext, loaded_state=loaded_state)
        return gen

    def writeback_check(self, n, key, gen_id):
        """書き戻してよいかを調べる (カートリッジには何も書かない)。問題が無ければ確認用の要約を返す。"""
        if not self.cfg.get("writeback", "enabled", default=False):
            raise SafetyError("writeback_disabled", "カートリッジへの書き戻しは無効になっています (サーバーの設定で有効にできます)")
        s = self._require_present(n)
        g = self.saves.game(key)
        if not g:
            raise SafetyError("unknown_game", "このゲームの記録がありません")
        pf = platforms.get(g["platform"])
        if pf.family not in self.dev.capabilities.save_write:
            raise SafetyError("unsupported", f"{pf.name} のカートリッジには書き戻せません")
        untested = not pf.write_verified
        if untested and not self.cfg.get("writeback", "allow_untested", default=False):
            raise SafetyError("untested_platform", f"{pf.name} への書き戻しはまだ実機で確認していないため、無効にしています")
        # カートリッジ取り違え防止: ROM を読んだときと同じセッション (抜かれていない) で、同じゲームであること
        if s.game_key != key:
            raise SafetyError("need_reverify", "挿さっているカートリッジがこのゲームと一致するか確認できません。"
                              "先にカートリッジを読み込んで (ROM の SHA-256 を照合して) ください。")
        e = self.cache.get(n, s.session)
        if e is None or e.sha256 != g["rom_sha256"]:
            raise SafetyError("need_reverify", "ROM の SHA-256 を照合できません。カートリッジを読み込み直してください。")
        gen = self.saves.get(key, gen_id)
        if gen is None:
            raise SafetyError("unknown_save", "指定したセーブがありません")
        return s, g, pf, gen, untested

    def writeback(self, n, key, gen_id, client, confirm=False, first_time_ok=False, untested_ok=False,
                  state_origin_ok=False, stale_ok=False):
        s, g, pf, gen, untested = self.writeback_check(n, key, gen_id)
        if untested and not untested_ok:
            raise SafetyError("confirm_untested", f"{pf.name} への書き戻しは実機で未確認です。それでも書き込みますか?")
        if not g.get("writeback_confirmed") and not first_time_ok:
            raise SafetyError("confirm_first_time", "このゲームで初めての書き戻しです。元のセーブはバックアップしてから書き込みます。")
        if gen.get("loaded_state") and not state_origin_ok:
            raise SafetyError("confirm_state_origin", "このセーブは、ステートロードの後に作られたものです。"
                              "古い状態に戻ったセーブでカートリッジを上書きする可能性があります。", state=gen["loaded_state"])
        data = self.saves.data(key, gen_id)
        sopts = g.get("save_options") or {}
        with self.dev_lock:
            s = self._require_present(n, s.session)
            cur, _ = self.dev.read_save(n, sopts)
            cur_sha = hashlib.sha256(cur).hexdigest()
            # 古いセーブによる上書きの防止: カートリッジのセーブが、この世代の元 (base) から変わっていないか
            if gen.get("base_sha256") and cur_sha != gen["base_sha256"] and cur_sha != gen["sha256"] and not stale_ok:
                raise SafetyError("stale", "カートリッジのセーブが、このセーブを作った後に変わっています "
                                  "(ほかの機械で遊んだ可能性があります)。上書きすると、カートリッジの新しい進行が失われます。",
                                  cart_sha256=cur_sha, base_sha256=gen["base_sha256"])
            if len(cur) != len(data):
                raise SafetyError("size_mismatch", f"セーブの大きさが違います (カートリッジ {len(cur)} / ファイル {len(data)} バイト)")
            if not confirm:
                return {"dry_run": True, "changed": sum(1 for a, b in zip(cur, data) if a != b), "size": len(data),
                        "untested": untested, "platform": pf.id}
            # 書き込み前に今のカートリッジの中身も世代として残す (2 重のバックアップ)
            self.saves.add(key, cur, "cart", base_sha256=cur_sha, ext=pf.save_ext, note="書き戻し前のバックアップ",
                           cart_session=s.session)
            self.emit("writeback_start", slot=n, game_key=key, warning="書き込み中はカートリッジと USB を抜かないでください")
            try:
                r = self.dev.write_save(n, data, self.saves.backup_dir(key), confirm=lambda summary: True, options=sopts)
            finally:
                self.emit("writeback_end", slot=n, game_key=key)
        if r.get("verified"):
            self.saves.mark(key, gen_id, synced_to_cart=True, written_at=time.strftime("%Y-%m-%dT%H:%M:%S%z"))
            self.saves.upsert_game(key, writeback_confirmed=True, cart_save_sha256=gen["sha256"])
            # 書き戻した後のカートリッジの中身を新しい base として記録する
            self.saves.add(key, data, "cart", base_sha256=gen["sha256"], ext=pf.save_ext, note="書き戻し後",
                           cart_session=s.session)
        return {**r, "untested": untested}

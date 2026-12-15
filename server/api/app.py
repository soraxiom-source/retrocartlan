"""
HTTP REST API と WebSocket (仕様は docs/API_SPECIFICATION.md)。

すべて /api/v1 の下。/api/v1/info と /api/v1/pair 以外は X-RCLAN-Token が必要。
Switch の自作 HTTP クライアントでも扱えるよう、バイナリは本文そのまま、付随情報はヘッダか JSON で返す。
"""

import asyncio
import hashlib
import json
import os
import re
import logging
import uuid
from pathlib import Path

from fastapi import Depends, FastAPI, Header, Query, Request, WebSocket, WebSocketDisconnect
from fastapi.responses import FileResponse, HTMLResponse, JSONResponse, Response

from .. import platforms
from ..auth import is_lan
from ..config import API_VERSION, VERSION
from ..devices.base import DeviceError, NotSupported
from ..reader_dashboard import ReaderDashboard
from ..saves.store import Conflict, write_json
from ..savestates.store import StateError
from ..service import SafetyError

log = logging.getLogger("rclan")


def _err(status, code, message, **detail):
    return JSONResponse({"error": code, "message": message, "detail": detail}, status_code=status)


def create_app(svc, auth, cfg, mock=None):
    app = FastAPI(title="RetroCart LAN", version=VERSION)
    app.state.svc = svc
    dashboard = ReaderDashboard(cfg)

    # ---------------------------------------------------------------- 共通
    @app.middleware("http")
    async def lan_only(request: Request, call_next):
        host = request.client.host if request.client else ""
        if cfg.get("lan_only", default=True) and not is_lan(host):
            return _err(403, "not_lan", "家庭内 LAN からのみ接続できます")
        return await call_next(request)

    @app.exception_handler(SafetyError)
    async def _safety(request, e):
        status = 403 if e.code in ("writeback_disabled", "untested_platform", "unsupported") else 409
        return _err(status, e.code, str(e), **e.detail)

    @app.exception_handler(Conflict)
    async def _conflict(request, e):
        return _err(409, "conflict", str(e), **e.detail)

    @app.exception_handler(NotSupported)
    async def _ns(request, e):
        return _err(501, "not_supported", str(e))

    @app.exception_handler(DeviceError)
    async def _dev(request, e):
        return _err(503, "device_error", str(e))

    @app.exception_handler(StateError)
    async def _state(request, e):
        return _err(400, "bad_state", str(e))

    @app.exception_handler(KeyError)
    async def _key(request, e):
        return _err(404, "not_found", f"見つかりません: {e}")

    def client(x_rclan_token: str = Header(None), token: str = Query(None)):
        c = auth.check(x_rclan_token or token)
        if c is None:
            raise _AuthError()
        return c

    class _AuthError(Exception):
        pass

    @app.exception_handler(_AuthError)
    async def _auth(request, e):
        return _err(401, "unauthorized", "ペアリングしてください (サーバーに表示されている 6 桁の番号を入力)")

    async def run(fn, *a, **kw):
        return await asyncio.get_running_loop().run_in_executor(None, lambda: fn(*a, **kw))

    # ---------------------------------------------------------------- 情報・認証
    @app.get("/api/v1/info")
    def info():
        return {"service": "retrocartlan", "name": cfg["server_name"], "version": VERSION, "api": API_VERSION,
                "auth_required": auth.required, "device": svc.dev.name, "mock": mock is not None}

    @app.post("/api/v1/pair")
    async def pair(request: Request):
        body = await request.json()
        try:
            cid, token = auth.pair(body.get("pin", ""), body.get("name", "client"))
        except PermissionError as e:
            return _err(403, "bad_pin", str(e))
        return {"client_id": cid, "token": token}

    @app.get("/api/v1/clients")
    def clients(c=Depends(client)):
        return auth.clients()

    @app.get("/", response_class=HTMLResponse)
    def home(request: Request):
        local = request.client and request.client.host in ("127.0.0.1", "::1", "testclient")
        return _home_html(cfg, svc, auth.pin if local else None)

    @app.get("/reader", response_class=HTMLResponse, include_in_schema=False)
    def reader_dashboard(request: Request):
        if request.client is None or request.client.host not in ("127.0.0.1", "::1", "testclient"):
            return _err(404, "not_found", "この画面はサーバーのMacで開いてください")
        if request.url.hostname not in ("127.0.0.1", "::1", "localhost", "testserver"):
            return _err(404, "not_found", "localhostで開いてください")
        return HTMLResponse(dashboard.render(), headers={"Cache-Control": "no-store"})

    # ---------------------------------------------------------------- 装置とスロット
    @app.get("/api/v1/status")
    def status(c=Depends(client)):
        return {**svc.status(), "server": {"name": cfg["server_name"], "version": VERSION},
                "writeback": cfg.get("writeback")}

    @app.get("/api/v1/platforms")
    def plist(c=Depends(client)):
        return [platforms.to_json(p) for p in platforms.PLATFORMS.values()]

    @app.get("/api/v1/slots")
    def slots(c=Depends(client)):
        return [svc.slot_detail(i) for i in range(len(svc.slots))]

    @app.get("/api/v1/slots/{n}")
    def slot(n: int, c=Depends(client)):
        return svc.slot_detail(n)

    @app.post("/api/v1/slots/{n}/reload")
    async def reload(n: int, c=Depends(client)):
        return await run(svc.reload, n)

    @app.post("/api/v1/slots/{n}/prepare")
    async def prepare(n: int, request: Request, c=Depends(client)):
        body = await _json(request)
        return svc.prepare(n, body.get("options") or {}).to_json()

    @app.get("/api/v1/jobs/{job_id}")
    def job(job_id: str, c=Depends(client)):
        return svc.jobs[job_id].to_json()

    @app.post("/api/v1/jobs/{job_id}/cancel")
    def cancel(job_id: str, c=Depends(client)):
        svc.jobs[job_id].cancel = True
        return {"ok": True}

    @app.get("/api/v1/slots/{n}/rom")
    def rom(n: int, session: int, c=Depends(client)):
        e = svc.rom(n, session)
        return Response(e.read(), media_type="application/octet-stream",
                        headers={"X-RCLAN-SHA256": e.sha256, "X-RCLAN-Platform": e.platform,
                                 "Content-Disposition": f'attachment; filename="game{e.ext}"', "Cache-Control": "no-store"})

    @app.post("/api/v1/slots/{n}/launch")
    async def launch(n: int, request: Request, c=Depends(client)):
        body = await _json(request)
        return svc.launch(n, body.get("session"), c[0], c[1], body.get("core"))

    @app.post("/api/v1/slots/{n}/heartbeat")
    async def heartbeat(n: int, request: Request, c=Depends(client)):
        body = await _json(request)
        return svc.heartbeat(n, c[0], body.get("session", -1))

    @app.post("/api/v1/slots/{n}/release")
    async def release(n: int, request: Request, c=Depends(client)):
        body = await _json(request)
        return svc.release(n, c[0], body.get("play_seconds", 0))

    @app.post("/api/v1/slots/{n}/writeback")
    async def writeback(n: int, request: Request, c=Depends(client)):
        b = await _json(request)
        return await run(svc.writeback, n, b["game_key"], b["save_id"], c[0], confirm=bool(b.get("confirm")),
                         first_time_ok=bool(b.get("first_time_ok")), untested_ok=bool(b.get("untested_ok")),
                         state_origin_ok=bool(b.get("state_origin_ok")), stale_ok=bool(b.get("stale_ok")))

    # ---------------------------------------------------------------- ゲームと通常セーブ
    @app.get("/api/v1/games")
    def games(c=Depends(client)):
        return [svc._game_summary(g["key"]) for g in svc.saves.list_games()]

    @app.get("/api/v1/games/{key}")
    def game(key: str, c=Depends(client)):
        if not svc.saves.game(key):
            raise KeyError(key)
        return svc._game_summary(key)

    @app.post("/api/v1/games/register")
    async def register(request: Request, c=Depends(client)):
        b = await _json(request)
        try:
            return svc.register_game(b.get("platform", ""), b.get("rom_sha256", ""), b.get("rom_size", 0),
                                     b.get("title", ""), b.get("code", ""), b.get("crc32", ""))
        except KeyError:
            return _err(400, "bad_platform", "機種が正しくありません")

    @app.put("/api/v1/readers/rom")
    async def reader_rom(request: Request, c=Depends(client),
                         x_rclan_platform: str = Header(None), x_rclan_title: str = Header(""),
                         x_rclan_code: str = Header(""), x_rclan_sha256: str = Header(None),
                         x_rclan_source: str = Header("3ds-reader")):
        """3DS LLのリーダーからROMをストリーム受信する。

        数GBの3DSカートでもRAMへ載せない。途中切断・上限超過・SHA不一致なら.partを即削除する。
        """
        try:
            pf = platforms.get(x_rclan_platform or "")
        except KeyError:
            return _err(400, "bad_platform", "X-RCLAN-Platform は NDS または 3DS を指定してください")
        if pf.id not in ("NDS", "3DS"):
            return _err(400, "bad_platform", "3DS LL から受け取れるのはDS/3DSカートだけです")
        max_bytes = int(cfg.get("reader", "max_rom_bytes", default=8 * 1024 * 1024 * 1024))
        declared = request.headers.get("content-length")
        declared_size = None
        if declared:
            try:
                declared_size = int(declared)
            except ValueError:
                return _err(400, "bad_length", "Content-Length が正しくありません")
            if declared_size < 0:
                return _err(400, "bad_length", "Content-Length が正しくありません")
            if declared_size > max_bytes:
                return _err(413, "too_large", "ROMが受信上限を超えています", max=max_bytes)
        part = svc.received_dir / f"upload-{uuid.uuid4().hex}.part"
        metadata = part.with_suffix(".json")
        size = 0
        digest = hashlib.sha256()
        try:
            write_json(metadata, {"title": x_rclan_title[:128] or pf.name, "total": declared_size})
            fd = os.open(part, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
            with os.fdopen(fd, "wb") as out:
                async for chunk in request.stream():
                    if not chunk:
                        continue
                    size += len(chunk)
                    if size > max_bytes:
                        raise OverflowError
                    digest.update(chunk)
                    out.write(chunk)
                out.flush()
                os.fsync(out.fileno())
            sha = digest.hexdigest()
            if x_rclan_sha256 and sha != x_rclan_sha256.lower():
                part.unlink(missing_ok=True)
                return _err(400, "checksum", "転送中にROMが壊れました。もう一度送ってください。",
                            expected=x_rclan_sha256.lower(), actual=sha)
            if size < 0x200:
                part.unlink(missing_ok=True)
                return _err(400, "bad_rom", "ROMデータが小さすぎます")
            with part.open("rb") as f:
                head = f.read(0x200)
            if pf.id == "3DS" and head[0x100:0x104] not in (b"NCCH", b"NCSD"):
                part.unlink(missing_ok=True)
                return _err(400, "bad_rom", "3DS/CXIのヘッダーを確認できません")
            if pf.id == "NDS":
                code = head[0x0c:0x10]
                if len(code) != 4 or not all(0x20 < b < 0x7f for b in code) or head[0x14] > 12:
                    part.unlink(missing_ok=True)
                    return _err(400, "bad_rom", "DS ROMのヘッダーを確認できません")
            game = svc.register_received_rom(part, pf.id, sha, size, x_rclan_title, x_rclan_code,
                                             str(x_rclan_source)[:32])
            return {"ok": True, "sha256": sha, "size": size, "game": game}
        except OverflowError:
            part.unlink(missing_ok=True)
            return _err(413, "too_large", "ROMが受信上限を超えています", max=max_bytes)
        except (OSError, asyncio.CancelledError):
            part.unlink(missing_ok=True)
            raise
        finally:
            metadata.unlink(missing_ok=True)

    @app.delete("/api/v1/games/{key}/rom")
    def received_rom_delete(key: str, c=Depends(client)):
        """3DS LL から届いた ROM を Mac から消す (セーブ・ステートは残す)"""
        e = svc.received_rom(key)
        e["path"].unlink(missing_ok=True)
        svc.emit("rom_deleted", game_key=key)
        return {"deleted": True}

    @app.post("/api/v1/games/{key}/cart-save")
    async def reader_cart_save(key: str, request: Request, c=Depends(client)):
        """3DS LL のリーダーが DS カートリッジから読んだセーブ (カートリッジの今の中身) を受け取る"""
        data = await request.body()
        return svc.register_cart_save(key, data)

    @app.get("/api/v1/games/{key}/rom")
    def received_rom(key: str, c=Depends(client)):
        e = svc.received_rom(key)
        return FileResponse(e["path"], media_type="application/octet-stream",
                            filename=f"game{e['ext']}",
                            headers={"X-RCLAN-SHA256": e["sha256"], "X-RCLAN-Platform": e["platform"],
                                     "Cache-Control": "no-store"})

    @app.post("/api/v1/games/{key}/launch-host")
    def launch_received_host(key: str, c=Depends(client)):
        return svc.launch_received_host(key)

    # ---------------------------------------------------------------- e カード (仮想 e リーダー用)
    def _ecards():
        """[{id, name, folder, data() }] マリオ4 のステージは sma4-ecard で本物のカード番号・日本語名にする"""
        from ..extras import sma4
        out, seen = [], set()
        for fname, label, data in sma4.library():
            cid = hashlib.sha1(("sma4:" + fname).encode()).hexdigest()[:16]
            out.append({"id": cid, "name": label, "folder": "マリオ4 ステージ", "data": (lambda d=data: d)})
            seen.add(fname)
        for d in cfg.get("ecards", "dirs", default=[]) or []:
            base = Path(d).expanduser()
            if not base.is_dir():
                continue
            for p in sorted(base.rglob("*.bin")):
                if p.name in seen:
                    continue
                try:
                    if p.stat().st_size != 2112:
                        continue
                except OSError:
                    continue
                cid = hashlib.sha1(str(p).encode()).hexdigest()[:16]
                out.append({"id": cid, "name": p.stem, "folder": p.parent.name, "data": p.read_bytes})
        return out

    ecard_pin = {"id": None}   # Mac の画面で「次に読ませる」に選んだカード。Switch の一覧のいちばん上に出す

    @app.get("/api/v1/ecards")
    def ecards(c=Depends(client)):
        out = [{k: v for k, v in e.items() if k != "data"} for e in _ecards()]
        pinned = [e for e in out if e["id"] == ecard_pin["id"]]
        if pinned:
            top = dict(pinned[0], name="★ Mac で選んだ: " + pinned[0]["name"], pinned=True)
            out = [top] + [e for e in out if e["id"] != ecard_pin["id"]]
        return out

    @app.post("/api/v1/ecards/pin")
    async def ecard_pin_set(request: Request, c=Depends(client)):
        """Mac から「次に Switch で読ませるカード」を選ぶ。id が空なら解除"""
        cid = (await _json(request)).get("id") or None
        if cid and not any(e["id"] == cid for e in _ecards()):
            raise KeyError(cid)
        ecard_pin["id"] = cid
        svc.emit("ecard_pinned", id=cid)
        return {"pinned": cid}

    # ---------------------------------------------------------------- Mac から Switch のゲームへ送る (バトルチップ・e カード)
    # Switch の再生用 NRO (mGBA) がゲーム中に GET /api/v1/push を見ていて、seq が変わったら反映する
    push = {"seq": 0, "kind": "", "name": "", "flavor": 0, "chip": 0, "ecard": ""}

    @app.get("/api/v1/push")
    def push_get(c=Depends(client)):
        return push

    @app.post("/api/v1/push/chip")
    async def push_chip(request: Request, c=Depends(client)):
        """バトルチップを挿す。flavor 4 = バトルチップゲート (エグゼ4/4.5), 5 = プログレスチップゲート (エグゼ5),
        6 = ビーストリンクゲート (エグゼ6), 7 = 同 北米版。chip は mGBA のチップ番号 (0 = 抜く)"""
        b = await _json(request)
        try:
            flavor, chip = int(b.get("flavor", 0)), int(b.get("chip", 0))
        except (TypeError, ValueError):
            return _err(400, "bad_chip", "flavor と chip は数で指定してください")
        if flavor not in (4, 5, 6, 7) or not 0 <= chip <= 0xFFFF:
            return _err(400, "bad_chip", "flavor は 4〜7、chip は 0〜65535 です")
        push.update(seq=push["seq"] + 1, kind="chip", flavor=flavor, chip=chip, ecard="",
                    name=str(b.get("name", ""))[:80])
        svc.emit("push", what="chip", chip=chip)
        return push

    @app.post("/api/v1/push/ecard")
    async def push_ecard(request: Request, c=Depends(client)):
        """e カードを、いま遊んでいるゲームの仮想 e リーダーにすぐ入れる (Switch の一覧のいちばん上にも出す)"""
        cid = (await _json(request)).get("id") or ""
        e = next((e for e in _ecards() if e["id"] == cid), None)
        if e is None:
            raise KeyError(cid)
        ecard_pin["id"] = cid
        push.update(seq=push["seq"] + 1, kind="ecard", flavor=0, chip=0, ecard=cid, name=e["name"][:80])
        svc.emit("push", what="ecard", id=cid)
        return push

    @app.get("/api/v1/ecards/{cid}")
    def ecard(cid: str, c=Depends(client)):
        for e in _ecards():
            if e["id"] == cid:
                data = e["data"]()
                return Response(data, media_type="application/octet-stream",
                                headers={"X-RCLAN-SHA256": hashlib.sha256(data).hexdigest()})
        raise KeyError(cid)

    @app.get("/api/v1/catalog")
    def catalog(c=Depends(client)):
        return svc.catalog.stats()

    @app.post("/api/v1/catalog/update")
    def catalog_update(c=Depends(client)):
        svc.catalog.update_all_async()
        return {"started": True}

    @app.get("/api/v1/covers/{cover_id}")
    def cover_by_id(cover_id: str, c=Depends(client)):
        if not re.fullmatch(r"[0-9a-f]{16}", cover_id):
            raise KeyError(cover_id)
        p = svc.catalog.dir / "covers" / f"{cover_id}.png"
        if not p.exists():
            raise KeyError(cover_id)
        return Response(p.read_bytes(), media_type="image/png")

    @app.get("/api/v1/games/{key}/cover")
    def cover(key: str, c=Depends(client)):
        p = svc.cover_path(key)
        if p is None:
            raise KeyError(key)
        return Response(p.read_bytes(), media_type="image/png")

    @app.patch("/api/v1/games/{key}")
    async def game_edit(key: str, request: Request, c=Depends(client)):
        """表示するタイトルを手で変える (空にすると No-Intro の名前に戻る)"""
        if not svc.saves.game(key):
            raise KeyError(key)
        b = await _json(request)
        svc.saves.upsert_game(key, title_custom=str(b.get("title", ""))[:64])
        return svc._game_summary(key)

    @app.post("/api/v1/games/{key}/launch")
    def launch_game(key: str, c=Depends(client)):
        return svc.launch_game(key)

    @app.post("/api/v1/games/{key}/playtime")
    async def playtime(key: str, request: Request, c=Depends(client)):
        b = await _json(request)
        return svc.saves.add_playtime(key, b.get("seconds", 0))

    @app.get("/api/v1/games/{key}/saves")
    def saves(key: str, c=Depends(client)):
        return svc.saves.generations(key)

    @app.get("/api/v1/games/{key}/saves/{gen}")
    def save_data(key: str, gen: str, c=Depends(client)):
        g = svc.saves.get(key, gen)
        if g is None:
            raise KeyError(gen)
        return Response(svc.saves.data(key, gen), media_type="application/octet-stream",
                        headers={"X-RCLAN-SHA256": g["sha256"], "X-RCLAN-Save-Id": g["id"]})

    @app.post("/api/v1/games/{key}/saves")
    async def upload_save(key: str, request: Request, c=Depends(client),
                          x_rclan_base: str = Header(None), x_rclan_parent: str = Header(None),
                          x_rclan_loaded_state: str = Header(None), x_rclan_sha256: str = Header(None),
                          force: int = Query(0)):
        data = await request.body()
        import hashlib
        if x_rclan_sha256 and hashlib.sha256(data).hexdigest() != x_rclan_sha256.lower():
            return _err(400, "checksum", "転送中にセーブが壊れました。もう一度送ってください。")
        return svc.upload_save(key, data, c[1], x_rclan_base or None, x_rclan_parent or None,
                               loaded_state=x_rclan_loaded_state or None, force=bool(force))

    @app.post("/api/v1/games/{key}/saves/{gen}/restore")
    def restore(key: str, gen: str, c=Depends(client)):
        """過去の世代を、次に起動するときのセーブとして選び直す (カートリッジには書かない)。"""
        g = svc.saves.get(key, gen)
        if g is None:
            raise KeyError(gen)
        cart = svc.saves.latest(key, "cart")
        return svc.saves.add(key, svc.saves.data(key, gen), "client", base_sha256=cart["sha256"] if cart else None,
                             parent=gen, client=c[1], note=f"{gen} から復元", ext=platforms.get(svc.saves.game(key)["platform"]).save_ext)

    # ---------------------------------------------------------------- ステートセーブ
    @app.get("/api/v1/games/{key}/states")
    def states(key: str, c=Depends(client), rom_sha256: str = None, core: str = None, core_version: str = None,
               state_format: str = None):
        from ..savestates.store import compatible
        out = svc.states.list(key)
        if rom_sha256:
            for m in out:
                m["compatible"] = compatible(m, rom_sha256, core, core_version, state_format)
        return out

    @app.get("/api/v1/games/{key}/states/{slot}")
    def state_get(key: str, slot: str, c=Depends(client)):
        data, m = svc.states.get(key, slot)
        return Response(data, media_type="application/octet-stream",
                        headers={"X-RCLAN-SHA256": m["sha256"], "X-RCLAN-Meta": json.dumps(m, ensure_ascii=True)})

    @app.put("/api/v1/games/{key}/states/{slot}")
    async def state_put(key: str, slot: str, request: Request, c=Depends(client), x_rclan_meta: str = Header(None)):
        meta = json.loads(x_rclan_meta or "{}")
        meta["client"] = c[1]
        return svc.states.put(key, slot, await request.body(), meta)

    @app.put("/api/v1/games/{key}/states/{slot}/screenshot")
    async def shot_put(key: str, slot: str, request: Request, c=Depends(client)):
        svc.states.put_screenshot(key, slot, await request.body())
        return {"ok": True}

    @app.get("/api/v1/games/{key}/states/{slot}/screenshot")
    def shot_get(key: str, slot: str, c=Depends(client)):
        png = svc.states.screenshot(key, slot)
        if png is None:
            raise KeyError(slot)
        return Response(png, media_type="image/png")

    @app.patch("/api/v1/games/{key}/states/{slot}")
    async def state_rename(key: str, slot: str, request: Request, c=Depends(client)):
        return svc.states.rename(key, slot, (await _json(request)).get("name", ""))

    @app.delete("/api/v1/games/{key}/states/{slot}")
    def state_delete(key: str, slot: str, c=Depends(client)):
        return {"deleted": svc.states.delete(key, slot)}

    # ---------------------------------------------------------------- イベント (WebSocket)
    @app.websocket("/api/v1/events")
    async def events(ws: WebSocket, token: str = Query(None)):
        if auth.check(token) is None:
            await ws.close(code=4401)
            return
        await ws.accept()
        loop = asyncio.get_running_loop()
        q = asyncio.Queue(maxsize=256)

        def cb(ev):
            loop.call_soon_threadsafe(lambda: q.full() or q.put_nowait(ev))
        svc.listeners.append(cb)
        try:
            await ws.send_json({"event": "hello", **svc.status()})
            while True:
                await ws.send_json(await q.get())
        except (WebSocketDisconnect, RuntimeError):
            pass
        finally:
            svc.listeners.remove(cb)

    # ---------------------------------------------------------------- メモリビューア (server/memory)
    from ..memory.api import register as register_memory
    register_memory(app, client, auth, cfg)

    # ---------------------------------------------------------------- モック装置の操作 (mock のときだけ)
    if mock is not None:
        from ..devices.mock import MockCart

        @app.post("/api/v1/mock/slots/{n}/insert")
        async def mock_insert(n: int, request: Request, c=Depends(client)):
            mock.insert(n, MockCart.from_spec(await request.json()))
            svc.poll_once(block=True)
            return svc.slot_detail(n)

        @app.post("/api/v1/mock/slots/{n}/remove")
        def mock_remove(n: int, c=Depends(client)):
            mock.remove(n)
            svc.poll_once(block=True)
            return svc.slot_detail(n)

        @app.post("/api/v1/mock/faults")
        async def mock_faults(request: Request, c=Depends(client)):
            mock.faults = set((await request.json()).get("faults", []))
            return {"faults": sorted(mock.faults)}

        @app.post("/api/v1/mock/attached")
        async def mock_attached(request: Request, c=Depends(client)):
            mock.attached = bool((await request.json()).get("attached", True))
            svc.poll_once(block=True)
            return {"attached": mock.attached}

    return app


async def _json(request):
    try:
        b = await request.body()
        return json.loads(b) if b else {}
    except ValueError:
        return {}


def _home_html(cfg, svc, pin):
    st = svc.status()
    rows = "".join(
        f"<tr><td>{s['slot']}</td><td>{'あり' if s['present'] else 'なし'}</td><td>{s['family']}</td>"
        f"<td>{(s['info'] or {}).get('title', '') if s['info'] else (s['info_error'] or '')}</td></tr>"
        for s in st["slots"])
    pin_html = (f"<p class=pin>ペアリング番号 <b>{pin}</b></p><p>Switch の RetroCart LAN でこの番号を入力してください。</p>"
                if pin else "<p>ペアリング番号は、サーバーを動かしている機械 (localhost) で開いたときだけ表示します。</p>")
    dev = st["device"]
    return f"""<!doctype html><html lang=ja><meta charset=utf-8><meta name=viewport content="width=device-width">
<meta http-equiv=refresh content=5><title>RetroCart LAN</title>
<style>body{{font-family:-apple-system,sans-serif;margin:2em;max-width:40em}}.pin b{{font-size:2.4em;letter-spacing:.2em}}
td,th{{padding:.3em .8em;border-bottom:1px solid #ccc}}</style>
<h1>RetroCart LAN サーバー</h1>{pin_html}
{('<p><a href="/reader">3DS LLの転送状況と操作方法</a></p>' if pin else '')}
<p><a href="/memory">メモリビューア (ゲームのメモリを見る・書き換える)</a></p>
<p>装置: {dev.get('name')} ({'接続中' if dev.get('connected') else '未接続'})</p>
<table><tr><th>スロット</th><th>カートリッジ</th><th>系統</th><th>タイトル</th></tr>{rows}</table>
<p>書き戻し: {'有効' if cfg.get('writeback', 'enabled') else '無効 (初期設定)'}</p>
<p style="color:#777">任天堂・サイバーガジェットとは関係のない非公式プロジェクトです。</p></html>"""

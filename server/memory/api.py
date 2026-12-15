"""
メモリビューアの HTTP / WebSocket API。create_app から register() で追加する。

  GET  /memory                         画面 (初回はペアリング番号を入れる)
  GET  /api/v1/memory/status
  POST /api/v1/memory/connect          {"adapter":"rclmem","host":"127.0.0.1","port":39390}
                                       {"adapter":"sysbotbase","host":"192.168.x.x","port":6000}
  POST /api/v1/memory/disconnect
  GET  /api/v1/memory/snapshot
  GET  /api/v1/memory/read?addr=02024284&len=256[&space=heap]   生のメモリ (16 進)
  POST /api/v1/memory/write            {"addr":"02024284","data":"0A0B"[,"space"]}  生の書き換え
  POST /api/v1/memory/edit             {"target":"party:0","field":"iv_hp","value":31}
  WS   /api/v1/memory/events?token=    memory_status / memory_snapshot
書き換え (write / edit) は settings.json の memory.write_enabled が true のときだけ。
"""

import asyncio
from pathlib import Path

from fastapi import Depends, Query, Request, WebSocket, WebSocketDisconnect
from fastapi.responses import HTMLResponse, JSONResponse

from .adapters import AdapterError
from .games import GameError
from .service import MemoryService, MemoryWriteDisabled

PAGE = Path(__file__).with_name("page.html")


def _err(status, code, message):
    return JSONResponse({"error": code, "message": message, "detail": {}}, status_code=status)


def _addr(v):
    try:
        return int(str(v).removeprefix("0x").removeprefix("0X"), 16)
    except ValueError as e:
        raise GameError(f"アドレスは 16 進で指定してください: {v}") from e


def register(app, client, auth, cfg, msvc=None):
    msvc = msvc or MemoryService(cfg)
    app.state.memory = msvc

    @app.exception_handler(AdapterError)
    async def _adapter(request, e):
        return _err(503, "memory_unreachable", str(e))

    @app.exception_handler(GameError)
    async def _game(request, e):
        return _err(400, "memory_bad_request", str(e))

    @app.exception_handler(MemoryWriteDisabled)
    async def _wd(request, e):
        return _err(403, "memory_write_disabled",
                    "書き換えは無効です。settings.json の memory.write_enabled を true にしてサーバーを起動し直してください")

    async def run(fn, *a, **kw):
        return await asyncio.get_running_loop().run_in_executor(None, lambda: fn(*a, **kw))

    @app.get("/memory", response_class=HTMLResponse, include_in_schema=False)
    def page():
        return HTMLResponse(PAGE.read_text(encoding="utf-8"), headers={"Cache-Control": "no-store"})

    @app.get("/api/v1/memory/status")
    def status(c=Depends(client)):
        return msvc.status()

    @app.post("/api/v1/memory/connect")
    async def connect(request: Request, c=Depends(client)):
        body = await request.json()
        kind = body.pop("adapter", "rclmem")
        opts = {k: body[k] for k in ("host", "port") if body.get(k) not in (None, "")}
        return await run(msvc.connect, kind, **opts)

    @app.post("/api/v1/memory/disconnect")
    async def disconnect(c=Depends(client)):
        await run(msvc.disconnect)
        return msvc.status()

    @app.get("/api/v1/memory/snapshot")
    async def snapshot(c=Depends(client)):
        snap = await run(msvc.poll_once)
        return {"seq": msvc.status()["seq"], "snapshot": snap or msvc.snapshot, "error": msvc.error}

    @app.get("/api/v1/memory/read")
    async def read(addr: str, len: int = 256, space: str = None, c=Depends(client)):  # noqa: A002
        kw = {"space": space} if space else {}
        data = await run(msvc.read_raw, _addr(addr), len, **kw)
        return {"addr": f"{_addr(addr):08X}", "len": len, "hex": data.hex().upper()}

    @app.post("/api/v1/memory/write")
    async def write(request: Request, c=Depends(client)):
        body = await request.json()
        try:
            data = bytes.fromhex(body.get("data", ""))
        except ValueError as e:
            raise GameError("data は 16 進で指定してください") from e
        kw = {"space": body["space"]} if body.get("space") else {}
        await run(msvc.write_raw, _addr(body.get("addr", "")), data, **kw)
        return {"written": len(data)}

    @app.post("/api/v1/memory/edit")
    async def edit(request: Request, c=Depends(client)):
        body = await request.json()
        mon = await run(msvc.write_field, body.get("target", ""), body.get("field", ""), body.get("value"))
        return {"ok": True, "result": mon}

    @app.websocket("/api/v1/memory/events")
    async def events(ws: WebSocket, token: str = Query(None)):
        if auth.check(token) is None:
            await ws.close(code=4401)
            return
        await ws.accept()
        loop = asyncio.get_running_loop()
        q = asyncio.Queue(maxsize=64)

        def cb(ev):
            def put():
                if q.full():           # 画面が追いつかないときは古いものを捨てる
                    q.get_nowait()
                q.put_nowait(ev)
            loop.call_soon_threadsafe(put)
        msvc.listeners.append(cb)
        try:
            await ws.send_json({"event": "memory_status", **msvc.status()})
            if msvc.snapshot is not None:
                await ws.send_json({"event": "memory_snapshot", "seq": msvc.status()["seq"], "snapshot": msvc.snapshot})
            while True:
                await ws.send_json(await q.get())
        except (WebSocketDisconnect, RuntimeError):
            pass
        finally:
            msvc.listeners.remove(cb)

    return msvc

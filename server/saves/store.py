"""
ゲームごとの記録と通常セーブ (ゲーム内セーブ) の世代管理。

data_dir/games/<game_key>/
  game.json              タイトル・機種・ROM の SHA-256・プレイ時間・書き戻し確認済みか など
  saves/index.json       世代の一覧 (新しい順ではなく作った順)
  saves/<gen>.sav        セーブ本体 (元のゲーム機と同じ形式のまま。加工しない)
  device-backups/        書き戻しの直前に装置ドライバが取ったバックアップ
  states/                ステートセーブ (savestates/store.py)

世代 (generation) の source:
  cart    カートリッジから読んだもの (=その時点のカートリッジの中身。最初の 1 つは original として消さない)
  client  Switch などがゲーム終了時に送ってきたもの
  restore 過去の世代を「最新」として選び直したもの
"""

import hashlib
import json
import os
import threading
import time
import uuid
from pathlib import Path


def _now():
    return time.strftime("%Y-%m-%dT%H:%M:%S%z")


def atomic_write(path, data):
    path = Path(path)
    tmp = path.with_name(f".{path.name}.{uuid.uuid4().hex[:8]}.tmp")
    mode = "wb" if isinstance(data, (bytes, bytearray)) else "w"
    with open(tmp, mode, **({} if mode == "wb" else {"encoding": "utf-8"})) as f:
        f.write(data)
        f.flush()
        os.fsync(f.fileno())
    os.replace(tmp, path)


def write_json(path, obj):
    atomic_write(path, json.dumps(obj, ensure_ascii=False, indent=2))


def read_json(path, default):
    try:
        return json.loads(Path(path).read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return default


class Conflict(Exception):
    """複数端末からの同時更新など。HTTP 409 にする。"""

    def __init__(self, msg, **detail):
        super().__init__(msg)
        self.detail = detail


class SaveStore:
    def __init__(self, games_dir, keep_generations=30):
        self.root = Path(games_dir)
        self.keep = keep_generations
        self._lock = threading.RLock()

    # ---- ゲーム
    def game_dir(self, key):
        if not key or "/" in key or ".." in key:
            raise ValueError("bad game key")
        d = self.root / key
        (d / "saves").mkdir(parents=True, exist_ok=True)
        return d

    def game(self, key):
        return read_json(self.root / key / "game.json", None)

    def upsert_game(self, key, **fields):
        with self._lock:
            d = self.game_dir(key)
            g = read_json(d / "game.json", {"key": key, "created": _now(), "play_seconds": 0, "writeback_confirmed": False})
            g.update({k: v for k, v in fields.items() if v is not None})
            write_json(d / "game.json", g)
            return g

    def list_games(self):
        out = []
        for d in sorted(self.root.iterdir()) if self.root.exists() else []:
            g = read_json(d / "game.json", None)
            if g:
                out.append(g)
        return out

    def add_playtime(self, key, seconds):
        with self._lock:
            g = self.game(key) or {}
            return self.upsert_game(key, play_seconds=int(g.get("play_seconds", 0)) + max(0, int(seconds)),
                                    last_played=_now())

    # ---- 世代
    def _index(self, key):
        return read_json(self.game_dir(key) / "saves" / "index.json", [])

    def generations(self, key):
        return self._index(key)

    def latest(self, key, source=None):
        gens = [g for g in self._index(key) if source is None or g["source"] == source]
        return gens[-1] if gens else None

    def get(self, key, gen_id):
        for g in self._index(key):
            if g["id"] == gen_id:
                return g
        return None

    def data(self, key, gen_id):
        g = self.get(key, gen_id)
        if g is None:
            raise KeyError(gen_id)
        b = (self.game_dir(key) / "saves" / g["file"]).read_bytes()
        if hashlib.sha256(b).hexdigest() != g["sha256"]:
            raise IOError(f"セーブ {gen_id} のファイルが壊れています")
        return b

    def add(self, key, data, source, base_sha256=None, parent=None, client=None, note="", **extra):
        """新しい世代を足す。中身が直前の同じ source の世代と同じなら足さずにそれを返す。"""
        with self._lock:
            d = self.game_dir(key) / "saves"
            idx = self._index(key)
            sha = hashlib.sha256(data).hexdigest()
            if idx and idx[-1]["sha256"] == sha and idx[-1]["source"] == source:
                return idx[-1]
            gid = time.strftime("%Y%m%d-%H%M%S") + "-" + uuid.uuid4().hex[:6]
            ext = extra.pop("ext", ".sav")
            fname = f"{gid}{ext}"
            atomic_write(d / fname, data)
            if hashlib.sha256((d / fname).read_bytes()).hexdigest() != sha:
                raise IOError("セーブを正しく保存できませんでした")
            g = {"id": gid, "file": fname, "created": _now(), "source": source, "sha256": sha, "size": len(data),
                 "base_sha256": base_sha256, "parent": parent, "client": client, "note": note,
                 "original": source == "cart" and not any(x["source"] == "cart" for x in idx),
                 "synced_to_cart": source == "cart", **extra}
            idx.append(g)
            self._prune(key, idx)
            write_json(d / "index.json", idx)
            return g

    def mark(self, key, gen_id, **fields):
        with self._lock:
            idx = self._index(key)
            for g in idx:
                if g["id"] == gen_id:
                    g.update(fields)
            write_json(self.game_dir(key) / "saves" / "index.json", idx)

    def _prune(self, key, idx):
        """古い世代を消す。最初にカートリッジから読んだもの (original) と、カートリッジ未反映の最新は残す。"""
        while len(idx) > self.keep:
            victim = next((g for g in idx[:-1] if not g.get("original")), None)
            if victim is None:
                break
            idx.remove(victim)
            try:
                (self.game_dir(key) / "saves" / victim["file"]).unlink()
            except OSError:
                pass

    def upload(self, key, data, client, base_sha256, parent, force=False, **extra):
        """端末からのセーブ受け取り。parent (この端末が起動時に受け取った世代) より新しい client 世代が
        別の端末から来ていたら Conflict (同時更新の防止)。"""
        with self._lock:
            idx = self._index(key)
            pos = {g["id"]: i for i, g in enumerate(idx)}
            latest = self.latest(key, "client")
            if latest and parent and latest["id"] != parent and not force:
                if parent not in pos or pos[latest["id"]] > pos[parent]:
                    raise Conflict("別の端末が先に新しいセーブを送っています", latest=latest["id"], parent=parent)
            return self.add(key, data, "client", base_sha256=base_sha256, parent=parent, client=client, **extra)

    def backup_dir(self, key):
        d = self.game_dir(key) / "device-backups"
        d.mkdir(exist_ok=True)
        return d

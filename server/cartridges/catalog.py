"""
正式なタイトルとパッケージ画像。

- タイトル: libretro-database の No-Intro DAT (metadat/no-intro/*.dat) と ROM の CRC32 / SHA-1 を照合する
- 画像: libretro-thumbnails の Named_Boxarts (No-Intro の名前と同じファイル名)
名前の一覧は 11 機種分をまとめて取得して data_dir/catalog/catalog.db (SQLite) に、画像は遊んだソフトだけ games/<key>/cover.png に保存する。
取得できない (オフラインなど) ときは何もしない。リポジトリには同梱しない (画像は各社の著作物)。
"""

import logging
import re
import threading
import urllib.parse
import urllib.request
import zlib
import hashlib
import json
import sqlite3
import time
from pathlib import Path

log = logging.getLogger("rclan")

DAT_URL = "https://raw.githubusercontent.com/libretro/libretro-database/master/metadat/no-intro/{}.dat"
# 日本語名など (Retool の metadata、BSD-3-Clause。No-Intro のデータベースから集めたもの)
LOCAL_URL = "https://raw.githubusercontent.com/unexpectedpanda/retool-clonelists-metadata/main/metadata/{}.json"
LOCAL_SYSTEMS = {
    "GBA": "Nintendo - Game Boy Advance (No-Intro)", "GB": "Nintendo - Game Boy (No-Intro)",
    "GBC": "Nintendo - Game Boy Color (No-Intro)", "FC": "Nintendo - Nintendo Entertainment System (No-Intro)",
    "SFC": "Nintendo - Super Nintendo Entertainment System (No-Intro)",
    "SNES": "Nintendo - Super Nintendo Entertainment System (No-Intro)",
    "MD": "Sega - Mega Drive - Genesis (No-Intro)", "GENESIS": "Sega - Mega Drive - Genesis (No-Intro)",
    "PCE": "NEC - PC Engine - TurboGrafx-16 (No-Intro)", "TG16": "NEC - PC Engine - TurboGrafx-16 (No-Intro)",
    "SGX": "NEC - PC Engine SuperGrafx (No-Intro)",
    "NDS": "Nintendo - Nintendo DS (No-Intro)", "3DS": "Nintendo - Nintendo 3DS (No-Intro)",
}
THUMB_URL = "https://raw.githubusercontent.com/libretro-thumbnails/{}/master/Named_Boxarts/{}.png"

SYSTEMS = {
    "GBA": "Nintendo - Game Boy Advance",
    "GB": "Nintendo - Game Boy",
    "GBC": "Nintendo - Game Boy Color",
    "FC": "Nintendo - Nintendo Entertainment System",
    "SFC": "Nintendo - Super Nintendo Entertainment System",
    "SNES": "Nintendo - Super Nintendo Entertainment System",
    "MD": "Sega - Mega Drive - Genesis",
    "GENESIS": "Sega - Mega Drive - Genesis",
    "PCE": "NEC - PC Engine - TurboGrafx 16",
    "TG16": "NEC - PC Engine - TurboGrafx 16",
    "SGX": "NEC - PC Engine SuperGrafx",
    "NDS": "Nintendo - Nintendo DS",
    "3DS": "Nintendo - Nintendo 3DS",
}

ROM_RE = re.compile(r'rom \(\s*name "[^"]*"\s+size (\d+)\s+crc ([0-9A-Fa-f]{8})(?:\s+md5 \S+)?(?:\s+sha1 ([0-9A-Fa-f]{40}))?')


def rom_body(platform, rom):
    """No-Intro と同じ形 (FC は iNES ヘッダを除く) にする"""
    if platform == "FC" and rom[:4] == b"NES\x1a":
        return rom[16:]
    return rom


def hashes(platform, rom):
    body = rom_body(platform, rom)
    return {"crc32": f"{zlib.crc32(body):08X}", "sha1": hashlib.sha1(body).hexdigest().upper(), "size": len(body)}


def thumb_name(name):
    return re.sub(r'[&*/:`<>?\\|"]', "_", name)


class Catalog:
    """名前の一覧を SQLite (data_dir/catalog/catalog.db) に持つ。
    update_all() で 11 機種分をまとめて取得する (サーバー起動時に、無いか 30 日以上前なら裏で実行)。
    一覧に無い機種を引いたときは、その機種だけ取得する。"""

    REFRESH_DAYS = 30

    def __init__(self, data_dir, enabled=True):
        self.dir = Path(data_dir) / "catalog"
        self.dir.mkdir(exist_ok=True)
        self.enabled = enabled
        self.db_path = self.dir / "catalog.db"
        self._lock = threading.Lock()
        with self._db() as db:
            db.executescript("""
                CREATE TABLE IF NOT EXISTS titles (system TEXT, name TEXT, crc TEXT, size INTEGER, sha1 TEXT, serial TEXT);
                CREATE INDEX IF NOT EXISTS titles_sha1 ON titles (sha1);
                CREATE INDEX IF NOT EXISTS titles_crc ON titles (crc, size);
                CREATE TABLE IF NOT EXISTS local_names (system TEXT, name TEXT, local_name TEXT, PRIMARY KEY (system, name));
                CREATE TABLE IF NOT EXISTS sources (system TEXT, kind TEXT, updated REAL, count INTEGER, PRIMARY KEY (system, kind));
            """)

    def _db(self):
        return sqlite3.connect(self.db_path, timeout=30)

    def _fetch(self, url, timeout=30):
        req = urllib.request.Request(url, headers={"User-Agent": "RetroCartLAN"})
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return r.read()

    def _updated(self, system, kind):
        with self._db() as db:
            r = db.execute("SELECT updated FROM sources WHERE system=? AND kind=?", (system, kind)).fetchone()
        return r[0] if r else None

    def _load_dat(self, system):
        """No-Intro DAT を取得してデータベースに入れる"""
        text = self._fetch(DAT_URL.format(urllib.parse.quote(system))).decode("utf-8", "replace")
        rows, name, serial = [], None, ""
        for line in text.splitlines():
            t = line.strip()
            if t.startswith("name ") and name is None:
                name = t[5:].strip().strip('"')
            elif t.startswith("serial ") and name:
                serial = t[7:].strip().strip('"')
            elif t.startswith("rom (") and name:
                m = ROM_RE.search(t)
                if m:
                    rs = re.search(r'serial "([^"]+)"', t)
                    rows.append((system, name, m.group(2).upper(), int(m.group(1)), (m.group(3) or "").upper(),
                                 serial or (rs.group(1) if rs else "")))
            elif t == ")":
                name, serial = None, ""
        with self._lock, self._db() as db:
            db.execute("DELETE FROM titles WHERE system=?", (system,))
            db.executemany("INSERT INTO titles VALUES (?,?,?,?,?,?)", rows)
            db.execute("INSERT OR REPLACE INTO sources VALUES (?,?,?,?)", (system, "dat", time.time(), len(rows)))
        return len(rows)

    def _load_local(self, system):
        """Retool の metadata から、その国の言葉の名前 (localName) を入れる"""
        data = json.loads(self._fetch(LOCAL_URL.format(urllib.parse.quote(system))))
        rows = [(system, k, v["localName"]) for k, v in data.items() if isinstance(v, dict) and v.get("localName")]
        with self._lock, self._db() as db:
            db.execute("DELETE FROM local_names WHERE system=?", (system,))
            db.executemany("INSERT OR REPLACE INTO local_names VALUES (?,?,?)", rows)
            db.execute("INSERT OR REPLACE INTO sources VALUES (?,?,?,?)", (system, "local", time.time(), len(rows)))
        return len(rows)

    def _ensure(self, system, kind, force=False):
        if not self.enabled:
            return
        t = self._updated(system, kind)
        if t and not force and time.time() - t < self.REFRESH_DAYS * 86400:
            return
        try:
            n = (self._load_dat if kind == "dat" else self._load_local)(system)
            log.info("名前の一覧を更新しました: %s (%s) %d 件", system, kind, n)
        except Exception as e:
            log.info("名前の一覧を取得できませんでした (%s %s): %s", system, kind, e)

    def update_all(self, force=False):
        """11 機種分の一覧をまとめて取得する"""
        for system in sorted(set(SYSTEMS.values())):
            self._ensure(system, "dat", force)
        for system in sorted(set(LOCAL_SYSTEMS.values())):
            self._ensure(system, "local", force)
        return self.stats()

    def update_all_async(self):
        threading.Thread(target=self.update_all, name="rclan-catalog-update", daemon=True).start()

    def stats(self):
        with self._db() as db:
            return [{"system": r[0], "kind": r[1], "count": r[3], "updated": r[2]}
                    for r in db.execute("SELECT * FROM sources ORDER BY system, kind")]

    def lookup(self, platform, sha1=None, crc32=None, size=None):
        system = SYSTEMS.get(platform)
        if not system:
            return None
        if not self._updated(system, "dat"):
            self._ensure(system, "dat")
        with self._db() as db:
            if sha1:
                r = db.execute("SELECT name FROM titles WHERE system=? AND sha1=?", (system, sha1.upper())).fetchone()
                if r:
                    return r[0]
            if crc32 and size:
                r = db.execute("SELECT name FROM titles WHERE system=? AND crc=? AND size=?",
                               (system, crc32.upper(), int(size))).fetchone()
                if r:
                    return r[0]
        return None

    def local_name(self, platform, name):
        """No-Intro の名前に対応する、その国の言葉の名前 (日本のソフトなら日本語名)。無ければ None"""
        system = LOCAL_SYSTEMS.get(platform)
        if not system or not name:
            return None
        if not self._updated(system, "local"):
            self._ensure(system, "local")
        with self._db() as db:
            r = db.execute("SELECT local_name FROM local_names WHERE system=? AND name=?", (system, name)).fetchone()
        return r[0] if r else None

    def lookup_serial(self, platform, serial, region=""):
        """カートリッジのヘッダにあるゲームコードから名前を引く (ROM を読む前に使える。GBA と MD)。
        同じコードが複数あれば、ヘッダの地域 (J なら Japan) に合うものを選ぶ。決められなければ None"""
        system = SYSTEMS.get(platform)
        if not system or not serial:
            return None
        if not self._updated(system, "dat"):
            self._ensure(system, "dat")
        norm = lambda x: re.sub(r"[^0-9A-Z]", "", x.upper().replace("GM ", "", 1) if x.upper().startswith("GM ") else x.upper())
        want = norm(serial)
        if len(want) < 4:
            return None
        with self._db() as db:
            names = sorted({r[0] for r in db.execute("SELECT name, serial FROM titles WHERE system=? AND serial!=''", (system,))
                            if norm(r[1]) == want})
        names = [n for n in names if not re.search(r"\((?:[^)]*\b(?:Proto|Beta|Demo|Sample|Kiosk)\b[^)]*)\)", n)] or names
        if len(names) > 1 and region:
            jp = [n for n in names if "Japan" in n]
            names = jp if region.upper().startswith("J") and jp else [n for n in names if "Japan" not in n] or names
        base = {re.sub(r"\s*\((?:Rev [^)]*)\)", "", n) for n in names}
        return sorted(names)[0] if len(base) == 1 else None

    @staticmethod
    def cover_id(platform, name):
        return hashlib.sha1(f"{SYSTEMS.get(platform, platform)}|{name}".encode()).hexdigest()[:16]

    def cover_file(self, platform, name, fetch=True):
        """名前ごとのパッケージ画像 (data_dir/catalog/covers/<id>.png)。fetch なら無ければ取得する。無ければ None"""
        d = self.dir / "covers"
        d.mkdir(exist_ok=True)
        p = d / f"{self.cover_id(platform, name)}.png"
        if not p.exists() and fetch:
            self.fetch_cover(platform, name, p)
        return p if p.exists() else None

    def fetch_cover(self, platform, name, dest):
        """パッケージ画像を保存する。既にあれば (手で置いたものも) 上書きしない。"""
        dest = Path(dest)
        if dest.exists():
            return True
        system = SYSTEMS.get(platform)
        if not (self.enabled and system and name):
            return False
        try:
            png = self._fetch(THUMB_URL.format(system.replace(" ", "_"), urllib.parse.quote(thumb_name(name))))
        except Exception as e:
            log.info("パッケージ画像が見つかりません (%s): %s", name, e)
            return False
        if not png.startswith(b"\x89PNG"):
            return False
        dest.write_bytes(png)
        return True

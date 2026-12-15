"""
クライアント認証 (家庭内 LAN 向けの簡単なもの)。

1. サーバーを起動すると 6 桁のペアリング番号 (PIN) を表示する (ターミナルと http://localhost:39380/ )
2. Switch などで PIN を入れると、端末ごとのトークンを発行する (data_dir/clients.json に SHA-256 で保存)
3. 以後は X-RCLAN-Token ヘッダでトークンを送る
"""

import hashlib
import ipaddress
import secrets
import threading
import time

from .saves.store import read_json, write_json


def is_lan(host):
    try:
        ip = ipaddress.ip_address(host)
    except ValueError:
        return host in ("testclient", "localhost")
    if ip.version == 6 and ip.ipv4_mapped:
        ip = ip.ipv4_mapped
    return ip.is_private or ip.is_loopback or ip.is_link_local


class Auth:
    def __init__(self, data_dir, required=True):
        self.file = data_dir / "clients.json"
        self.required = required
        self.pin = f"{secrets.randbelow(1000000):06d}"
        self._fails = []
        self._lock = threading.Lock()

    def _clients(self):
        return read_json(self.file, {})

    def pair(self, pin, name):
        with self._lock:
            now = time.time()
            self._fails = [t for t in self._fails if now - t < 60]
            if len(self._fails) >= 5:
                raise PermissionError("PIN の入力に続けて失敗したため、1 分待ってください")
            if not secrets.compare_digest(str(pin), self.pin):
                self._fails.append(now)
                raise PermissionError("PIN が違います")
            token = secrets.token_urlsafe(24)
            cid = secrets.token_hex(6)
            c = self._clients()
            c[cid] = {"name": str(name)[:40] or "client", "token_sha256": hashlib.sha256(token.encode()).hexdigest(),
                      "paired": time.strftime("%Y-%m-%dT%H:%M:%S%z")}
            write_json(self.file, c)
            self.pin = f"{secrets.randbelow(1000000):06d}"   # 使った PIN は無効にする
            return cid, token

    def check(self, token):
        """戻り値: (client_id, name)。認証不要の設定なら匿名を返す。"""
        if token:
            h = hashlib.sha256(token.encode()).hexdigest()
            for cid, c in self._clients().items():
                if secrets.compare_digest(c["token_sha256"], h):
                    return cid, c["name"]
        if not self.required:
            return "anonymous", "anonymous"
        return None

    def clients(self):
        return [{"id": k, "name": v["name"], "paired": v["paired"]} for k, v in self._clients().items()]

    def revoke(self, cid):
        c = self._clients()
        ok = c.pop(cid, None) is not None
        write_json(self.file, c)
        return ok

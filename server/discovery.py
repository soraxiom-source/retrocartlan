"""
サーバーの自動検出。

- UDP ブロードキャスト: クライアントがポート 39381 に "RCLAN_DISCOVER 1" を送ると、JSON で返事をする
  (Switch では mDNS より簡単で確実なので、こちらを主に使う。protocol/discovery.md)
- mDNS (zeroconf があれば): _retrocartlan._tcp.local. を登録する (Mac / PC / スマホ用)
"""

import json
import logging
import socket
import threading

from .config import API_VERSION, VERSION

log = logging.getLogger("rclan")
MAGIC = b"RCLAN_DISCOVER"


class DiscoveryResponder:
    def __init__(self, name, http_port, udp_port):
        self.name, self.http_port, self.udp_port = name, http_port, udp_port
        self._stop = threading.Event()
        self.sock = None
        self.zc = None

    def reply(self):
        return json.dumps({"service": "retrocartlan", "name": self.name, "port": self.http_port,
                           "version": VERSION, "api": API_VERSION}, ensure_ascii=False).encode()

    def start(self, mdns=True):
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("0.0.0.0", self.udp_port))
        self.sock.settimeout(0.5)
        threading.Thread(target=self._loop, name="rclan-discovery", daemon=True).start()
        if mdns:
            self._mdns()

    def _loop(self):
        while not self._stop.is_set():
            try:
                data, addr = self.sock.recvfrom(512)
            except socket.timeout:
                continue
            except OSError:
                break
            if data.startswith(MAGIC):
                try:
                    self.sock.sendto(self.reply(), addr)
                except OSError as e:
                    log.debug("discovery reply failed: %s", e)

    def _mdns(self):
        try:
            from zeroconf import ServiceInfo, Zeroconf
        except ImportError:
            log.info("zeroconf が無いので mDNS は使いません")
            return
        try:
            ip = _local_ip()
            info = ServiceInfo("_retrocartlan._tcp.local.", f"{socket.gethostname().split('.')[0]}._retrocartlan._tcp.local.",
                               addresses=[socket.inet_aton(ip)], port=self.http_port,
                               properties={"api": str(API_VERSION), "version": VERSION})
            self.zc = Zeroconf()
            self.zc.register_service(info)
            self._info = info
        except Exception as e:
            log.warning("mDNS の登録に失敗しました: %s", e)
            self.zc = None

    def stop(self):
        self._stop.set()
        if self.sock:
            self.sock.close()
        if self.zc:
            try:
                self.zc.unregister_service(self._info)
                self.zc.close()
            except Exception:
                pass


def _local_ip():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(("10.255.255.255", 1))
        return s.getsockname()[0]
    except OSError:
        return "127.0.0.1"
    finally:
        s.close()


def local_ip():
    return _local_ip()

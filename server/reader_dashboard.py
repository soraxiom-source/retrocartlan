"""Mac-local dashboard for cartridge uploads, including uploads already in flight."""

import argparse
import html
import ipaddress
import socket
import time
from http.server import BaseHTTPRequestHandler, HTTPServer

from .config import Config
from .saves.store import read_json

TAILSCALE_IPV4 = ipaddress.ip_network("100.64.0.0/10")


def mb(size):
    return f"{size / 1_000_000:,.1f} MB"


class ReaderDashboard:
    def __init__(self, cfg, known_sizes=None):
        self.cfg = cfg
        self.directory = cfg.data_dir / "reader-roms"
        self.known_sizes = known_sizes or {}
        self.samples = {}

    def transfers(self):
        rows = []
        now = time.monotonic()
        current = {}
        for path in sorted(self.directory.glob("upload-*.part")):
            try:
                info = path.stat()
            except FileNotFoundError:
                continue
            size = info.st_size
            metadata = read_json(path.with_suffix(".json"), {})
            title = html.escape(metadata.get("title") or "3DS LLからの転送")
            total = metadata.get("total") or self.known_sizes.get(path.name)
            previous_size, previous_time, old_rate = self.samples.get(path.name, (size, now, 0))
            elapsed = now - previous_time
            rate = max(0, size - previous_size) / elapsed if elapsed >= 1 else old_rate
            current[path.name] = (size, now, rate) if elapsed >= 1 or path.name not in self.samples else self.samples[path.name]
            amount = mb(size)
            bar = ""
            detail = f"{mb(rate)}/秒" if rate else "速度を計測中"
            if total:
                percentage = min(100, size * 100 / total)
                amount += f" / {mb(total)}"
                bar = f'<progress aria-label="転送進捗" max="{total}" value="{min(total, size)}"></progress>'
                detail = f"{percentage:.1f}% ・ {detail}"
                if rate and size < total:
                    minutes, seconds = divmod(int((total - size) / rate), 60)
                    detail += f" ・ 残り約{minutes}分{seconds:02d}秒"
            if time.time() - info.st_mtime > 30:
                detail = "30秒以上、受信量に変化がありません"
            rows.append(f'<div class="item"><strong>{title}</strong><span>{amount}</span>{bar}<small>{detail}</small></div>')
        self.samples = current
        return "".join(rows) or '<p class="muted">現在、受信中の転送はありません。</p>'

    def games(self):
        games = []
        for meta in (self.cfg.data_dir / "games").glob("*/game.json"):
            game = read_json(meta, {})
            platform = game.get("platform")
            extension = {"3DS": ".cxi", "NDS": ".nds"}.get(platform)
            sha = game.get("rom_sha256", "")
            if not extension or not isinstance(sha, str) or len(sha) != 64 or any(c not in "0123456789abcdef" for c in sha):
                continue
            try:
                info = (self.directory / f"rom-{sha}{extension}").stat()
            except FileNotFoundError:
                continue
            title = html.escape(game.get("title_custom") or game.get("title") or platform)
            games.append((info.st_mtime, f'<div class="item"><strong>{title}</strong><span>{platform} ・ {mb(info.st_size)}</span></div>'))
        return "".join(row for _, row in sorted(games, reverse=True)) or '<p class="muted">まだ受信済みゲームはありません。</p>'

    def render(self, show_local_link=True):
        try:
            with socket.create_connection(("127.0.0.1", self.cfg["http_port"]), timeout=0.3):
                status = "Macサーバー稼働中"
        except OSError:
            status = "Macサーバーに接続できません"
        local_link = (
            f'<p><a href="http://127.0.0.1:{self.cfg["http_port"]}/">ペアリング番号・サーバー情報</a></p>'
            if show_local_link else ""
        )
        return f"""<!doctype html>
<html lang="ja"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1">
<meta http-equiv="refresh" content="3"><title>RetroCart LAN | 転送状況</title>
<style>
:root {{color-scheme:light dark;--accent:#3568e8;--border:color-mix(in srgb,CanvasText 16%,Canvas)}}
* {{box-sizing:border-box}} body {{margin:0;background:Canvas;color:CanvasText;font:16px/1.65 -apple-system,BlinkMacSystemFont,sans-serif}}
main {{max-width:860px;margin:auto;padding:36px 20px}} header {{border-bottom:1px solid var(--border);padding-bottom:20px}}
h1 {{font-size:clamp(30px,6vw,50px);letter-spacing:-.045em;line-height:1.15;margin:.1em 0 .25em}}
h2 {{font-size:20px;margin:0 0 .6em}} h3 {{font-size:16px;margin:1em 0 .25em}}
section {{border:1px solid var(--border);border-radius:14px;padding:18px 22px;margin-top:16px}}
.muted,small {{opacity:.75}} .item {{display:grid;grid-template-columns:1fr auto;gap:4px 12px;padding:10px 0}}
.item+.item {{border-top:1px solid var(--border)}} small,progress {{grid-column:1/-1}} progress {{width:100%;height:16px;accent-color:var(--accent)}}
ol {{padding-left:1.4em;margin:0}} p {{margin:.35em 0}} a {{color:inherit}} @media(max-width:500px) {{.item {{grid-template-columns:1fr}}}}
</style></head>
<body><main><header><h1>RetroCart LAN</h1><p>{status} ・ 3秒ごとに更新</p></header>
<section><h2>受信状況</h2>{self.transfers()}</section>
<section><h2>受信済みゲーム</h2>{self.games()}</section>
<section><h2>操作方法</h2>
<h3>SDにダンプがある場合</h3><ol>
<li>3DS LLのRetroCart LAN Readerで、完成したダンプを選び <strong>A</strong> で送信します。</li>
<li>受信済み一覧に出たら、SwitchのRetroCart LANで <strong>L</strong> を押します。すでに一覧を開いている場合は <strong>B → L</strong> で更新します。</li>
<li>ゲームを選んで <strong>A</strong>。3DSタイトルはMacのAzaharで開きます。受信済みなら3DS LLの電源を切れます。</li>
</ol>
<h3>3DSカートを新たにダンプする場合</h3><ol>
<li>カートを挿してゲームを開き、<strong>L ＋ 十字キー下 ＋ SELECT</strong> を同時に押してRosalinaを開きます。</li>
<li><code>Miscellaneous options</code> → <code>Switch the hb. title to the current app.</code>。成功表示が出たらBでメニューを閉じます。</li>
<li>HOMEでゲームを終了し、同じゲームを開き直します。Homebrew Launcherで <strong>RetroCart LAN Reader</strong> を選びます。ダンプが終わるとMacに送信されます。</li>
</ol>
<h3>ゲームの通常起動に戻す</h3>
<p>送信が終わったらRosalinaを開き、<code>Miscellaneous options</code> → <code>Switch the hb. title to hblauncher_loader</code>。HOMEからソフトを終了して開き直します。切り替えを <code>Save settings</code> で保存していなければ、本体の再起動でも通常は戻ります。</p>
{local_link}</section>
</main></body></html>"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, default=39382)
    parser.add_argument("--data")
    parser.add_argument("--vpn-address", type=ipaddress.IPv4Address, help="Bind to this Mac's Tailscale IPv4 address")
    parser.add_argument("--upload-size", nargs=2, metavar=("PART_FILENAME", "BYTES"))
    args = parser.parse_args()
    if args.vpn_address and args.vpn_address not in TAILSCALE_IPV4:
        parser.error("--vpn-address must be in the Tailscale IPv4 range (100.64.0.0/10)")
    bind_address = str(args.vpn_address) if args.vpn_address else "127.0.0.1"
    hosts = {f"{bind_address}:{args.port}"}
    if not args.vpn_address:
        hosts.add(f"localhost:{args.port}")
    known_sizes = {args.upload_size[0]: int(args.upload_size[1])} if args.upload_size else {}
    dashboard = ReaderDashboard(Config(args.data), known_sizes)

    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            if (self.path not in ("/", "/reader") or self.headers.get("Host") not in hosts or
                    (args.vpn_address and ipaddress.ip_address(self.client_address[0]) not in TAILSCALE_IPV4)):
                self.send_error(404)
                return
            payload = dashboard.render(show_local_link=not args.vpn_address).encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)

        def log_message(self, *_):
            pass

    with HTTPServer((bind_address, args.port), Handler) as server:
        print(f"RetroCart LAN: http://{bind_address}:{args.port}/", flush=True)
        server.serve_forever()


if __name__ == "__main__":
    main()

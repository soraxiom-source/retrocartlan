# 3DS LLをDS/3DSカートリーダーにする

GodMode9は通常の読み込みに使わない。改造済み3DS LLで所有カートを読み、家庭内LAN経由でMacのRetroCart LANへ送る。転送済みのROMはMacのデータフォルダ内の `reader-roms/`（既定では `~/.retrocartlan/reader-roms/`）に保存され、サーバーを再起動してもSwitchの受信一覧から起動できる。転送完了後は3DS LLの電源を切ってよい。

## 構成

| カート | 3DS LL側 | 転送後 |
|---|---|---|
| DS | DSモードでSDの`/retrocartlan/inbox/`へ完全ダンプ → 3DS Readerが自動送信 | SwitchのmelonDSコア（未同梱）、またはMacのmelonDS |
| 3DS | カートタイトルのプロセスを対象に復号済みCXIを生成し、そのままHTTP送信 | MacのAzahar |

DSはTWL/DSモード中に現代のWPA2/WPA3 LANを使えないため、SDを機内の引き渡し場所にする。SDをMacに差し替える手作業はない。

## ビルド

Docker Desktopを起動して実行する。

```sh
./scripts/readers/build.sh
```

`dist/readers/RetroCartLAN-Reader.3dsx`と`RetroCartLAN-DS-Reader.nds`ができる。

## SDカードへの初回配置

1. `RetroCartLAN-Reader.3dsx`を`/3ds/retrocartlan/retrocartlan.3dsx`へ置く。
2. `RetroCartLAN-DS-Reader.nds`をTWiLight Menu++から起動できる場所へ置く。
3. Macのサーバー画面に出る6桁PINでリーダー用トークンを一度発行する。

```sh
curl -sS http://MACのIP:39380/api/v1/pair \
  -H 'Content-Type: application/json' \
  -d '{"pin":"6桁PIN","name":"3DS LL Reader"}'
```

4. 応答の`token`を使い、`/3ds/retrocartlan/server.cfg`を作る。

```ini
host=192.168.1.10
port=39380
token=応答のtoken
```

## DSカート

1. TWiLight Menu++でDS Readerを起動し、Aでダンプする。
2. STARTで終了し、Homebrew Launcherから3DS Readerを起動する。
3. Readerは未送信の`.nds`を自動検出しMacへ送る。成功したファイルだけSDから削除する。
4. SwitchのRetroCart LANでLを押し、受信したゲームを選ぶ。

## 3DSカート

SDのルートにReaderが生成した完成済みのCXIがあれば、Homebrew LauncherからReaderを開き、上下で選んでAで送信できる。この送信にゲームの起動先切り替えは不要。Readerの単体起動で新規の3DSカートを直接ダンプする機能は未実装。

braindump方式は「現在Homebrewの対象になっているタイトル」を読む。Luma3DSで対象を挿入カートに切り替える。

1. 3DSカートを挿してゲームを起動する。
2. `L + 十字キー下 + SELECT`でRosalina Menuを開き、`Miscellaneous options` → `Switch the hb. title to the current app.`を実行する。
3. HOMEで終了し、同じカートをもう一度起動するとHomebrew Launcherに入る。
4. RetroCart LAN Readerを起動する。CXIの生成後にMacへ自動送信する。
5. SwitchのRetroCart LANでLを押し、ゲームを選ぶとMacのAzaharを起動する。

ソフトを通常どおり起動するには、Rosalinaの `Miscellaneous options` で `Switch the hb. title to hblauncher_loader` を選び、開いているソフトを終了してから起動し直す。`Save settings` で切り替えを保存していなければ、3DS本体を再起動しても通常は元に戻る。

送信に失敗した場合はCXIをSDに残す。カートによってはこの旧braindump方式が動かない可能性があるため、現時点では実機未検証。GodMode9は復旧・切り分け用の代替手段であり、通常手順には含めない。

## Mac側エミュレータ

3DSはAzaharを`/Applications/Azahar.app`に配置する。別の場所なら`settings.json`の`host_launch.azahar`に実行ファイルの絶対パスを指定する。melonDSも同様に`host_launch.melonds`を使える。

## DS カートのセーブ (2026-11-27 追加)
- DS Reader で吸い出したあと、**カートリッジを挿したまま** 3DS Reader を起動すると、ROM を送った後にそのカートのセーブも読んで送る
- 送る前に、SD の .nds とカートのヘッダが一致するかを確かめる (別のソフトなら送らない)
- セーブ用メモリの種類は melonDS のソフト一覧 (約 6,800 本) で決め、**読み出しコマンドだけ**を使う (Checkpoint のように容量を調べるための書き込みはしない)。2 回読んで一致したものだけ送る
- 赤外線付きソフト (ゲームコードが I で始まる) とカート内 NAND セーブは未対応
- 受け取ったセーブは「カートリッジ由来」の世代になり、Switch の melonDS はそのセーブで始まる

## Switch での使い方
- メイン画面で **L** → 「DS・3DS」画面。A で遊ぶ (DS は Switch の melonDS、3DS は Mac の Azahar)、X で Mac の ROM を削除、Y で読み込み方
- 3DS LL から届くと、メイン画面に「届きました」と出る

# INSTALL_GUIDE — 入れ方

前提: Switch は CFW (Atmosphère) 導入済み・emuMMC。RetroCart LAN は CFW の導入や sysMMC の変更を行いません。

## Switch
SD カードに次のように置く (FTP や、SD カードを Mac に挿してコピー):
```
SD:/switch/retrocartlan/RetroCartLAN.nro
SD:/switch/retrocartlan/cores/rcl_mgba.nro          GBA
SD:/switch/retrocartlan/cores/rcl_gambatte.nro      GB / GBC
SD:/switch/retrocartlan/cores/rcl_fceumm.nro        FC
SD:/switch/retrocartlan/cores/rcl_snes9x.nro        SFC / SNES
SD:/switch/retrocartlan/cores/rcl_gpgx.nro          MD / GENESIS
SD:/switch/retrocartlan/cores/rcl_pce_fast.nro      PCE / TG16
SD:/switch/retrocartlan/cores/rcl_supergrafx.nro    SGX
```
- hbmenu は**タイトル上書き起動** (ゲームを起動しながら R を押す) がおすすめ。アルバムからの起動 (アプレットモード) はメモリが少なく、
  巻き戻し用メモリを確保できないことがある
- BIOS は不要 (mGBA は BIOS なしで起動する設定)。入れる場合は `SD:/retrocartlan/system/` に自分で用意したものを置く

## サーバー (Mac)
docs/BUILD_MACOS.md。

## レトロフリーク
アダプターから本体を外し、背面の USB-A 端子を延長ケーブルで Mac につなぐ (retrofreak-app と同じ)。

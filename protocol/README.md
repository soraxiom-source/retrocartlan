# protocol — サーバーとクライアントの取り決め

- HTTP API: docs/API_SPECIFICATION.md (API バージョン 1)
- 自動検出: UDP 39381 に `RCLAN_DISCOVER 1` → JSON `{"service":"retrocartlan","name","port","version","api"}`。mDNS `_retrocartlan._tcp.local.`
- Switch 内部の受け渡し: `sdmc:/retrocartlan/launch.json` (switch/source/common/launch.h の Launch 構造体と同じ項目)
  - ランチャーが書く: launcher, core, platform, family, title, game_key, rom_path, rom_sha256, save_path, save_sha256,
    save_base, save_parent, states_dir, server_host/port, token, slot, session, start_mode (0 通常 / 1 続き / 2 スロット), start_slot
  - 再生用 NRO が書く: finished=1, save_changed, save_result_sha256, loaded_state, loaded_state_older, play_seconds, cart_removed, states_changed
- 3DS / PC / スマホのクライアントは HTTP API だけで作れる (launch.json は Switch 専用)

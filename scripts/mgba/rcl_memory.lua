-- RetroCart LAN メモリビューア用: Mac 版 mGBA (0.10 以降) の Lua スクリプト
--
-- 使い方: mGBA の「ツール」→「スクリプト」→「ファイル」→「スクリプトを読み込む」でこのファイルを開く。
-- 127.0.0.1:39390 で RCL-MEM プロトコル v1 を待ち受ける (server/memory/adapters/rclmem.py)。
--   HELLO                → OK rclmem 1 gba <game_code> <title>
--   R <addr hex> <len>   → OK <data hex>
--   W <addr hex> <hex>   → OK
-- 外から触られないよう、つなげるのはこの Mac の中 (127.0.0.1) だけにしている。

local PORT = 39390
local MAX_READ = 0x40000

local server = nil
local clients = {}
local nextId = 1

local function hexEncode(s)
  return (s:gsub(".", function(c) return string.format("%02X", c:byte()) end))
end

local function handle(line)
  local cmd, a, b = line:match("^(%S+)%s*(%S*)%s*(%S*)")
  if not cmd then return "ERR 空の命令" end
  cmd = cmd:upper()
  if cmd == "HELLO" then
    if not emu then return "OK rclmem 1 gba ---- (ゲーム未起動)" end
    local code = emu:getGameCode() or "----"
    code = code:gsub("^AGB%-", "")
    return "OK rclmem 1 gba " .. code .. " " .. (emu:getGameTitle() or "")
  end
  if not emu then return "ERR ゲームが起動していません" end
  if cmd == "R" then
    local addr, len = tonumber(a, 16), tonumber(b)
    if not addr or not len or len < 1 or len > MAX_READ then return "ERR R の引数が正しくありません" end
    return "OK " .. hexEncode(emu:readRange(addr, len))
  elseif cmd == "W" then
    local addr = tonumber(a, 16)
    if not addr or #b == 0 or #b % 2 == 1 then return "ERR W の引数が正しくありません" end
    for i = 0, #b / 2 - 1 do
      local v = tonumber(b:sub(i * 2 + 1, i * 2 + 2), 16)
      if not v then return "ERR W のデータが 16 進ではありません" end
      emu:write8(addr + i, v)
    end
    return "OK"
  end
  return "ERR 知らない命令です: " .. cmd
end

local function dropClient(id)
  local c = clients[id]
  if c then
    c.sock:close()
    clients[id] = nil
    console:log("[rcl_memory] 切断 #" .. id)
  end
end

local function onReceive(id)
  local c = clients[id]
  while c do
    local data, err = c.sock:receive(65536)
    if data then
      c.buf = c.buf .. data
      while true do
        local nl = c.buf:find("\n", 1, true)
        if not nl then break end
        local line = c.buf:sub(1, nl - 1):gsub("\r$", "")
        c.buf = c.buf:sub(nl + 1)
        c.sock:send(handle(line) .. "\n")
      end
    else
      if err ~= socket.ERRORS.AGAIN then dropClient(id) end
      return
    end
  end
end

local function onAccept()
  local sock, err = server:accept()
  if err then return end
  local id = nextId
  nextId = nextId + 1
  clients[id] = { sock = sock, buf = "" }
  sock:add("received", function() onReceive(id) end)
  sock:add("error", function() dropClient(id) end)
  console:log("[rcl_memory] 接続 #" .. id)
end

server = socket.bind("127.0.0.1", PORT)
if not server then
  console:error("[rcl_memory] ポート " .. PORT .. " を開けません (別の mGBA で動いていませんか)")
else
  local ok, err = server:listen()
  if err then
    console:error("[rcl_memory] 待ち受けに失敗しました: " .. tostring(err))
  else
    server:add("received", onAccept)
    console:log("[rcl_memory] 127.0.0.1:" .. PORT .. " で待っています")
  end
end

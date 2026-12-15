#pragma once

#include <string>

// sdmc:/3ds/retrocartlan/server.cfg を読み、RetroCart LANへファイルをPUTする。
// 成功したときだけ true。元ファイルの削除は呼び出し側が行う。
bool rclUploadFile(const std::string& path, const std::string& platform,
                   const std::string& title, std::string& error, std::string* reply = nullptr);

// DSモードのリーダーや GodMode9 (/gm9/out) がSDに置いた .nds を全て送信する。
// 戻り値は送信数、失敗は -1。
int rclUploadPendingNds(std::string& error);

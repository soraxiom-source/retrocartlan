#pragma once
/* 挿さっている DS カートリッジのセーブを読む (読み出しコマンドだけを使い、カートリッジには書き込まない) */
#include <3ds.h>
#include <string>
#include <vector>

// 挿さっている DS カートリッジのヘッダ (先頭 0x200 バイト)。無ければ false
bool dsCartHeader(u8 header[0x200]);
// セーブを 2 回読み、一致したものを返す。セーブが無いソフトは空で true
bool dsReadSave(const u8 header[0x200], std::vector<u8>& out, std::string& error);

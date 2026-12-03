#pragma once
#include <Arduino.h>

// USBシリアル（CDC）でのPCとのやり取り。PCが要求し、M5Stackが応えるだけ。
//
//   PING                -> OK photo-upload-server/<ver>
//   HELLO <PC乱数32桁>   -> CHAL <M5乱数32桁> <HMAC("M5"+PC乱数+M5乱数)>
//   AUTH <HMAC("PC"+M5乱数+PC乱数)> -> OK | ERR AUTH
//   LIST                -> "<名前> <バイト数>" を1行ずつ、最後に END   （認証後のみ）
//   GET <名前>          -> OK <バイト数> <CRC32の16進8桁> の後にバイナリ （認証後のみ）
//   DEL <名前>          -> OK                                         （認証後のみ）
//   BYE                 -> OK   認証を切る（PCは取り込みの最後に必ず送る）
//
// 認証は、最後のコマンドから60秒経つか、USBの抜き差しがあると切れる。
//
// HMACはSHA-256、鍵は共有パスフレーズ。パスフレーズそのものはUSB上に流さない。
namespace serialproto {

void begin(const String& passphrase);
void poll();  // loopから呼ぶ

bool locked();         // AUTHを3回間違えて一時停止中か
bool hasPassphrase();  // パスフレーズが設定されているか

}  // namespace serialproto

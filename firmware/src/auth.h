#pragma once
#include <Arduino.h>

// WiFi側の認証：QRコードのワンタイムトークンと、ページを開いたときに渡すCookie。
// USB側（PC）の認証は serial_proto で別に行う。
namespace auth {

void begin();
void tick();  // loopから呼ぶ。期限切れのトークンを入れ替える

String token();
uint32_t tokenRemainingSec();

// トークンが正しければ消費して新しいトークンに入れ替え、Cookie用のIDを返す
bool consumeToken(const String& token, String& sidOut);

// Cookieヘッダーを確かめる。有効なら0以上のスロット番号、無効なら-1
int checkCookie(const String& cookieHeader);

// 1つのCookieで送れる量の上限（合計）
constexpr size_t MAX_BYTES_PER_COOKIE = 200UL * 1024 * 1024;

// そのCookieであと何バイト送れるか。無効なスロットなら0
size_t remainingBytes(int slot);

// 保存まで終わった写真の分だけ数える（再送や失敗した分は数えない）
void charge(int slot, size_t bytes);

// 無効なトークンが続いて受付を一時停止しているか
bool lockedOut();

}  // namespace auth

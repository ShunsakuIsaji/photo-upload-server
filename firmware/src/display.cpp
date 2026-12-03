#include "display.h"

#include <M5Unified.h>

#include "bus.h"

// 画面 320x240（横向き）
//   左 232px：QRコード（白地）
//   右  88px：残り時間・未取り込み枚数・状態
namespace {

constexpr int LEFT_W = 232;
constexpr int QR_X = 6;
constexpr int QR_Y = 10;
constexpr int QR_SIZE = 220;
constexpr int PANEL_X = LEFT_W + 6;
constexpr int LINE_H = 24;

String g_lastLeftKey;

}  // namespace

namespace display {

void begin() {
  bus::Guard g(5000);
  M5.Display.setRotation(1);
  M5.Display.setBrightness(128);
  M5.Display.setFont(&fonts::lgfxJapanGothic_16);
  M5.Display.fillScreen(TFT_BLACK);
}

void message(const String& line1, const String& line2) {
  bus::Guard g(2000);
  if (!g.ok()) return;
  auto& d = M5.Display;
  d.fillScreen(TFT_BLACK);
  d.setTextColor(TFT_WHITE, TFT_BLACK);
  d.drawString(line1.c_str(), 12, 96);
  if (line2.length()) d.drawString(line2.c_str(), 12, 124);
  g_lastLeftKey = "";
}

void refresh(const Status& s) {
  bus::Guard g(300);  // 取れなければこの回は描かない（受信を優先）
  if (!g.ok()) return;
  auto& d = M5.Display;

  // 左：QRコード。URLが変わったときだけ描き直す
  String key = s.url + "|" + s.leftMessage;
  if (key != g_lastLeftKey) {
    d.fillRect(0, 0, LEFT_W, 240, TFT_WHITE);
    if (s.url.length()) {
      d.qrcode(s.url.c_str(), QR_X, QR_Y, QR_SIZE, 1);
    } else {
      d.setTextColor(TFT_BLACK, TFT_WHITE);
      d.drawString(s.leftMessage.c_str(), 24, 110);
    }
    g_lastLeftKey = key;
  }

  // 右：状態（毎秒描き直す）
  d.fillRect(LEFT_W, 0, 320 - LEFT_W, 240, TFT_BLACK);
  int y = 10;
  auto line = [&](const String& text, uint16_t color) {
    d.setTextColor(color, TFT_BLACK);
    d.drawString(text.c_str(), PANEL_X, y);
    y += LINE_H;
  };

  if (s.url.length()) {
    char t[8];
    snprintf(t, sizeof t, "%lu:%02lu", (unsigned long)(s.remainSec / 60),
             (unsigned long)(s.remainSec % 60));
    line("QR有効", TFT_LIGHTGREY);
    line(t, TFT_WHITE);
  } else {
    y += LINE_H * 2;
  }
  y += 6;
  line("未取込", TFT_LIGHTGREY);
  line(String(s.pending) + "枚", s.pending > 0 ? TFT_YELLOW : TFT_WHITE);
  y += 6;
  if (s.uploading) {
    line("受信中", TFT_CYAN);
    line(String(s.progress) + "%", TFT_CYAN);
  } else {
    line("待機中", TFT_DARKGREY);
    y += LINE_H;
  }

  // 異常は一番下にまとめて出す
  y = 240 - LINE_H * 2 - 4;
  if (!s.sd) {
    line("SD異常", TFT_RED);
  } else if (!s.wifi) {
    line("WiFi断", TFT_RED);
  } else if (s.noPassphrase) {
    line("鍵未設定", TFT_ORANGE);
  } else if (s.usbLocked) {
    line("USB停止", TFT_ORANGE);
  }
}

}  // namespace display

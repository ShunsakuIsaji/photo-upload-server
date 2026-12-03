#pragma once
#include <Arduino.h>

struct AppConfig {
  String ssid;
  String password;
  uint16_t port = 80;
  String ntp = "ntp.nict.jp";
  String tz = "JST-9";
  String passphrase;  // PCとの相互認証用（NVSから読む）
};

namespace config {

constexpr size_t MIN_PASSPHRASE_LEN = 12;

// SDの /config.json を読む。passphrase が書かれていれば本体のフラッシュ（NVS）へ移し、
// config.json からは消す。
bool load(AppConfig& out);

}  // namespace config

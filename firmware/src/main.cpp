// photo-upload-server
// iPhoneから社内WiFi経由で請求書の写真を受け取り、SDカードに保存する。
// PCとはUSBシリアルでだけつながり、PCが取りに来たら渡して消す。

#include <M5Unified.h>
#include <WiFi.h>
#include <esp_idf_version.h>
#include <esp_task_wdt.h>

#include "app_config.h"
#include "auth.h"
#include "bus.h"
#include "display.h"
#include "serial_proto.h"
#include "storage.h"
#include "web.h"

namespace {

constexpr uint32_t WDT_TIMEOUT_S = 30;
constexpr uint32_t LOW_HEAP_BYTES = 40 * 1024;  // 空きメモリがこれを切ったら待機中に再起動

AppConfig g_cfg;

[[noreturn]] void fatal(const String& line1, const String& line2) {
  display::message(line1, line2);
  delay(30000);
  ESP.restart();
  while (true) {
  }
}

void setupWatchdog() {
#if ESP_IDF_VERSION_MAJOR >= 5
  esp_task_wdt_config_t wc = {};
  wc.timeout_ms = WDT_TIMEOUT_S * 1000;
  wc.idle_core_mask = 0;
  wc.trigger_panic = true;
  esp_task_wdt_reconfigure(&wc);
#else
  esp_task_wdt_init(WDT_TIMEOUT_S, true);
#endif
  esp_task_wdt_add(nullptr);
}

String uploadUrl() {
  String host = WiFi.localIP().toString();
  String port = g_cfg.port == 80 ? String() : ":" + String(g_cfg.port);
  return "http://" + host + port + "/?t=" + auth::token();
}

display::Status buildStatus() {
  display::Status s;
  s.wifi = WiFi.status() == WL_CONNECTED;
  s.sd = storage::ready();
  bool webLocked = auth::lockedOut();
  if (!s.sd) {
    s.leftMessage = "SDカードを確認してください";
  } else if (!s.wifi) {
    s.leftMessage = "WiFi接続待ち…";
  } else if (webLocked) {
    s.leftMessage = "一時停止中（1分）";
  } else {
    s.url = uploadUrl();
    s.remainSec = auth::tokenRemainingSec();
  }
  s.pending = storage::pendingCount();
  s.uploading = web::uploading();
  s.progress = web::progressPercent();
  s.usbLocked = serialproto::locked();
  s.noPassphrase = !serialproto::hasPassphrase();
  return s;
}

}  // namespace

void setup() {
  bus::init();
  auto m5cfg = M5.config();
  M5.begin(m5cfg);

  // USBシリアルはPC専用。ログは出さない
  Serial.setRxBufferSize(4096);
  Serial.setTxTimeoutMs(2000);
  Serial.begin(115200);

  display::begin();
  display::message("起動中…");

  if (!storage::begin()) fatal("SDカードを読めません", storage::lastError());
  storage::cleanupParts();
  if (!config::load(g_cfg)) fatal("config.json を読めません", "SDカードを確認してください");

  auth::begin();
  serialproto::begin(g_cfg.passphrase);

  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  WiFi.begin(g_cfg.ssid.c_str(), g_cfg.password.c_str());
  configTzTime(g_cfg.tz.c_str(), g_cfg.ntp.c_str());

  web::begin(g_cfg.port);
  setupWatchdog();
}

void loop() {
  esp_task_wdt_reset();
  M5.update();

  serialproto::poll();
  web::poll();
  auth::tick();

  static uint32_t lastRefresh = 0;
  if (millis() - lastRefresh >= 1000) {
    lastRefresh = millis();
    display::refresh(buildStatus());

    // 長時間動かしてメモリが減ってきたら、受信していないときに再起動する
    if (ESP.getFreeHeap() < LOW_HEAP_BYTES && !web::uploading()) ESP.restart();
  }
  delay(2);
}

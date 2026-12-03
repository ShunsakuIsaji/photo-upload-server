#include "serial_proto.h"

#include <esp_heap_caps.h>
#include <esp_system.h>
#include <esp_task_wdt.h>
#include <mbedtls/md.h>

#include <vector>

#include "app_config.h"
#include "bus.h"
#include "storage.h"

namespace {

constexpr const char* VERSION = "photo-upload-server/1.0";
// USBのCDCは、PCがポートを閉じてもM5からは見えない。認証が残ったままだと、後から開いた
// 別のプログラムが認証なしで使えてしまうので、少しでも間が空いたら認証を切る
constexpr uint32_t IDLE_MS = 60UL * 1000;
constexpr uint32_t LOCK_MS = 60UL * 1000;       // AUTHを3回間違えたら1分停止
constexpr uint8_t MAX_FAILS = 3;
constexpr size_t MAX_LINE = 200;
constexpr size_t CHUNK = 16 * 1024;

String g_pass;
String g_line;
bool g_overflow = false;

bool g_authed = false;
bool g_challenged = false;
String g_nonceP;
String g_nonceM;
uint32_t g_lastMs = 0;
uint8_t g_fails = 0;
bool g_locked = false;
uint32_t g_lockUntil = 0;

volatile bool g_usbReset = false;  // USBの抜き差し・バスリセットがあった（イベントタスクから立てる）

uint8_t* g_buf = nullptr;
uint32_t g_crcTable[256];

void reply(const String& s) {
  Serial.print(s);
  Serial.print('\n');
}

String randomHex(size_t bytes) {
  String s;
  s.reserve(bytes * 2);
  char b[3];
  for (size_t i = 0; i < bytes; i++) {
    snprintf(b, sizeof b, "%02x", (unsigned)(esp_random() & 0xFF));
    s += b;
  }
  return s;
}

bool isLowerHex(const String& s, size_t len) {
  if (s.length() != len) return false;
  for (size_t i = 0; i < len; i++) {
    char c = s[i];
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  }
  return true;
}

String hmacHex(const String& msg) {
  uint8_t out[32];
  mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256),
                  reinterpret_cast<const unsigned char*>(g_pass.c_str()), g_pass.length(),
                  reinterpret_cast<const unsigned char*>(msg.c_str()), msg.length(), out);
  char hex[65];
  for (int i = 0; i < 32; i++) snprintf(hex + i * 2, 3, "%02x", out[i]);
  hex[64] = '\0';
  return String(hex);
}

bool constantTimeEquals(const String& a, const String& b) {
  if (a.length() != b.length()) return false;
  uint8_t diff = 0;
  for (size_t i = 0; i < a.length(); i++) diff |= (uint8_t)a[i] ^ (uint8_t)b[i];
  return diff == 0;
}

void crcInit() {
  for (uint32_t i = 0; i < 256; i++) {
    uint32_t c = i;
    for (int k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
    g_crcTable[i] = c;
  }
}

// zlib の crc32() と同じ値になる
uint32_t crcUpdate(uint32_t crc, const uint8_t* p, size_t n) {
  crc = ~crc;
  while (n--) crc = g_crcTable[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
  return ~crc;
}

bool lockedNow() {
  if (g_locked && (int32_t)(g_lockUntil - millis()) > 0) return true;
  g_locked = false;
  return false;
}

// /inbox の外を触らせない。使える文字は英数字・ハイフン・ドットのみ
bool validName(const String& n) {
  if (n.length() < 5 || n.length() > 64) return false;
  if (n.indexOf("..") >= 0 || n.endsWith(".part")) return false;
  for (size_t i = 0; i < n.length(); i++) {
    char c = n[i];
    if (!isalnum((unsigned char)c) && c != '-' && c != '.') return false;
  }
  return true;
}

void closeFile(File& f) {
  bus::Guard g(5000);
  f.close();
}

void cmdList() {
  std::vector<storage::Entry> entries;
  if (!storage::list(entries)) {
    reply("ERR SD");
    return;
  }
  for (const auto& e : entries) reply(e.name + " " + String((unsigned long)e.size));
  reply("END");
}

void cmdGet(const String& name) {
  if (!validName(name)) {
    reply("ERR BADNAME");
    return;
  }
  String path = String(storage::INBOX) + "/" + name;
  File f;
  size_t size = 0;
  {
    bus::Guard g(3000);
    if (!g.ok()) {
      reply("ERR BUSY");
      return;
    }
    f = storage::fs().open(path, FILE_READ);
    if (!f || f.isDirectory()) {
      reply("ERR NOTFOUND");
      return;
    }
    size = f.size();
  }

  // 1回目：CRCを計算する。WiFi側を待たせないよう、ロックは1チャンクごとに取り直す
  uint32_t crc = 0;
  size_t pos = 0;
  while (pos < size) {
    size_t n;
    {
      bus::Guard g(3000);
      if (!g.ok()) break;
      n = f.read(g_buf, min(CHUNK, size - pos));
    }
    if (n == 0) break;
    crc = crcUpdate(crc, g_buf, n);
    pos += n;
    esp_task_wdt_reset();
  }
  if (pos != size) {
    closeFile(f);
    reply("ERR SD");
    return;
  }
  {
    bus::Guard g(3000);
    if (!g.ok() || !f.seek(0)) {
      f.close();
      reply("ERR SD");
      return;
    }
  }

  char header[48];
  snprintf(header, sizeof header, "OK %lu %08lx", (unsigned long)size, (unsigned long)crc);
  reply(header);

  // 2回目：本体を送る。PCが読まずに送信が詰まったら、タイムアウトで打ち切る
  pos = 0;
  while (pos < size) {
    size_t n;
    {
      bus::Guard g(3000);
      if (!g.ok()) break;
      n = f.read(g_buf, min(CHUNK, size - pos));
    }
    if (n == 0) break;
    size_t w = Serial.write(g_buf, n);
    if (w != n) break;
    pos += n;
    esp_task_wdt_reset();
  }
  closeFile(f);
  if (pos != size) {
    // 途中で切れた。PCはCRCが合わないので DEL しない。認証からやり直させる
    g_authed = false;
  }
}

void cmdDel(const String& name) {
  if (!validName(name)) {
    reply("ERR BADNAME");
    return;
  }
  String path = String(storage::INBOX) + "/" + name;
  size_t size = 0;
  bool removed = false;
  {
    bus::Guard g(3000);
    if (!g.ok()) {
      reply("ERR BUSY");
      return;
    }
    File f = storage::fs().open(path, FILE_READ);
    if (!f || f.isDirectory()) {
      reply("ERR NOTFOUND");
      return;
    }
    size = f.size();
    f.close();
    removed = storage::fs().remove(path);
  }
  if (!removed) {
    reply("ERR SD");
    return;
  }
  storage::adjustFree((int64_t)size);
  storage::adjustPending(-1);
  reply("OK");
}

void handle(const String& line) {
  g_lastMs = millis();
  int sp = line.indexOf(' ');
  String cmd = sp < 0 ? line : line.substring(0, sp);
  String arg = sp < 0 ? String() : line.substring(sp + 1);

  if (cmd == "PING") {
    reply(String("OK ") + VERSION);
    return;
  }
  if (cmd == "HELLO") {
    if (g_pass.length() < config::MIN_PASSPHRASE_LEN) {
      reply("ERR NOPASS");
      return;
    }
    if (lockedNow()) {
      reply("ERR LOCKED");
      return;
    }
    if (!isLowerHex(arg, 32)) {
      reply("ERR BADARG");
      return;
    }
    g_authed = false;
    g_nonceP = arg;
    g_nonceM = randomHex(16);
    g_challenged = true;
    reply("CHAL " + g_nonceM + " " + hmacHex("M5" + g_nonceP + g_nonceM));
    return;
  }
  if (cmd == "AUTH") {
    if (!g_challenged) {
      reply("ERR STATE");
      return;
    }
    g_challenged = false;
    if (lockedNow()) {
      reply("ERR LOCKED");
      return;
    }
    if (isLowerHex(arg, 64) && constantTimeEquals(arg, hmacHex("PC" + g_nonceM + g_nonceP))) {
      g_authed = true;
      g_fails = 0;
      reply("OK");
    } else {
      g_authed = false;
      if (++g_fails >= MAX_FAILS) {
        g_fails = 0;
        g_locked = true;
        g_lockUntil = millis() + LOCK_MS;
      }
      reply("ERR AUTH");
    }
    return;
  }
  if (cmd == "LIST" || cmd == "GET" || cmd == "DEL") {
    if (!g_authed) {
      reply("ERR NOAUTH");
      return;
    }
    if (cmd == "LIST") {
      cmdList();
    } else if (cmd == "GET") {
      cmdGet(arg);
    } else {
      cmdDel(arg);
    }
    return;
  }
  if (cmd == "BYE") {  // PCが取り込みを終えたら送る。認証を切る
    g_authed = false;
    g_challenged = false;
    reply("OK");
    return;
  }
  reply("ERR UNKNOWN");
}

void onUsbEvent(void*, esp_event_base_t, int32_t, void*) { g_usbReset = true; }

}  // namespace

namespace serialproto {

void begin(const String& passphrase) {
  g_pass = passphrase;
  crcInit();
  g_buf = static_cast<uint8_t*>(heap_caps_malloc(CHUNK, MALLOC_CAP_SPIRAM));
  if (!g_buf) g_buf = static_cast<uint8_t*>(malloc(CHUNK));
  // 抜き差しや別のPCへのつなぎ替えでは、認証を必ずやり直させる
  Serial.onEvent(ARDUINO_HW_CDC_CONNECTED_EVENT, onUsbEvent);
  Serial.onEvent(ARDUINO_HW_CDC_BUS_RESET_EVENT, onUsbEvent);
}

void poll() {
  if (g_usbReset) {
    g_usbReset = false;
    g_authed = false;
    g_challenged = false;
    g_line = "";
    g_overflow = false;
  }
  while (Serial.available() > 0) {
    int c = Serial.read();
    if (c < 0) break;
    if (c == '\n') {
      if (g_overflow) {
        reply("ERR TOOLONG");
      } else if (g_line.length() > 0) {
        handle(g_line);
        g_lastMs = millis();  // 大きいGETのあとすぐに切れないよう、終わった時点から数える
      }
      g_line = "";
      g_overflow = false;
    } else if (c == '\r') {
      // 無視
    } else if (g_line.length() < MAX_LINE) {
      g_line += (char)c;
    } else {
      g_overflow = true;
    }
  }
  if (g_authed && millis() - g_lastMs > IDLE_MS) g_authed = false;
}

bool locked() { return lockedNow(); }

bool hasPassphrase() { return g_pass.length() >= config::MIN_PASSPHRASE_LEN; }

}  // namespace serialproto

#include "storage.h"

#include <SD.h>
#include <SPI.h>

#include "bus.h"

namespace {

// CoreS3のSDカードのピン（CoreS3 Liteも同じ想定。動かない場合は回路図で確認）
constexpr int PIN_SCK = 36;
constexpr int PIN_MISO = 35;
constexpr int PIN_MOSI = 37;
constexpr int PIN_CS = 4;

bool g_ready = false;
String g_error;
uint64_t g_free = 0;
int g_pending = 0;
portMUX_TYPE g_mux = portMUX_INITIALIZER_UNLOCKED;

String baseName(const char* path) {
  String s(path);
  int i = s.lastIndexOf('/');
  return i >= 0 ? s.substring(i + 1) : s;
}

bool isPart(const String& name) { return name.endsWith(".part"); }

}  // namespace

namespace storage {

bool begin() {
  bus::Guard g(5000);
  if (!g.ok()) return false;
  SPI.begin(PIN_SCK, PIN_MISO, PIN_MOSI, PIN_CS);
  // カードによっては25MHzで通らないので、速度を下げて試す
  static const uint32_t FREQS[] = {25000000, 10000000, 4000000};
  for (uint32_t f : FREQS) {
    g_ready = SD.begin(PIN_CS, SPI, f);
    if (g_ready) break;
    SD.end();
  }
  if (!g_ready) {
    g_error = "カードが見えない/FAT32でない";
    return false;
  }
  if (SD.cardType() == CARD_NONE) {
    g_ready = false;
    g_error = "カードが挿さっていない";
    return false;
  }
  if (!SD.exists(INBOX) && !SD.mkdir(INBOX)) {
    g_ready = false;
    g_error = "/inbox を作れない";
    return false;
  }
  // usedBytes() はFAT全体を走査するので遅い。起動時に1回だけ測る
  uint64_t free = SD.totalBytes() - SD.usedBytes();
  portENTER_CRITICAL(&g_mux);
  g_free = free;
  portEXIT_CRITICAL(&g_mux);
  return true;
}

bool ready() { return g_ready; }

String lastError() { return g_error; }

fs::FS& fs() { return SD; }

void cleanupParts() {
  bus::Guard g(5000);
  if (!g.ok() || !g_ready) return;
  std::vector<String> parts;
  int count = 0;
  File dir = SD.open(INBOX);
  if (!dir) return;
  for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
    String name = baseName(f.name());
    bool isDir = f.isDirectory();
    f.close();
    if (isDir) continue;
    if (isPart(name)) {
      parts.push_back(String(INBOX) + "/" + name);
    } else {
      count++;
    }
  }
  dir.close();
  for (const auto& p : parts) SD.remove(p);
  portENTER_CRITICAL(&g_mux);
  g_pending = count;
  portEXIT_CRITICAL(&g_mux);
}

bool list(std::vector<Entry>& out) {
  out.clear();
  bus::Guard g(3000);
  if (!g.ok() || !g_ready) return false;
  File dir = SD.open(INBOX);
  if (!dir) return false;
  for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
    String name = baseName(f.name());
    bool isDir = f.isDirectory();
    size_t size = f.size();
    f.close();
    if (isDir || isPart(name)) continue;
    out.push_back({name, size});
  }
  dir.close();
  return true;
}

uint64_t freeBytes() {
  portENTER_CRITICAL(&g_mux);
  uint64_t v = g_free;
  portEXIT_CRITICAL(&g_mux);
  return v;
}

void adjustFree(int64_t delta) {
  portENTER_CRITICAL(&g_mux);
  if (delta < 0 && (uint64_t)(-delta) > g_free) {
    g_free = 0;
  } else {
    g_free += delta;
  }
  portEXIT_CRITICAL(&g_mux);
}

int pendingCount() {
  portENTER_CRITICAL(&g_mux);
  int v = g_pending;
  portEXIT_CRITICAL(&g_mux);
  return v;
}

void adjustPending(int delta) {
  portENTER_CRITICAL(&g_mux);
  g_pending += delta;
  if (g_pending < 0) g_pending = 0;
  portEXIT_CRITICAL(&g_mux);
}

}  // namespace storage

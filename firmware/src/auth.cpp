#include "auth.h"

#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

namespace {

constexpr uint32_t TOKEN_TTL_MS = 5UL * 60 * 1000;    // QRのトークン：5分
constexpr uint32_t COOKIE_TTL_MS = 60UL * 60 * 1000;  // Cookie：1時間
constexpr int SLOTS = 5;  // 有効なCookieは最大5件。超えたら古いものから捨てる

constexpr uint32_t BAD_WINDOW_MS = 60UL * 1000;
constexpr int BAD_LIMIT = 10;  // 1分間に10回、無効なトークンが来たら
constexpr uint32_t LOCK_MS = 60UL * 1000;  // 1分間受付を止める

constexpr size_t TOKEN_BYTES = 16;  // 128bit
constexpr size_t HEX_LEN = TOKEN_BYTES * 2;

struct Slot {
  char id[HEX_LEN + 1];
  uint32_t issuedMs;
  size_t bytes;
  bool used;
};

SemaphoreHandle_t g_mutex = nullptr;
char g_token[HEX_LEN + 1];
uint32_t g_tokenMs = 0;
Slot g_slots[SLOTS];
int g_bad = 0;
uint32_t g_badStart = 0;
bool g_locked = false;
uint32_t g_lockUntil = 0;

struct Lock {
  Lock() { xSemaphoreTake(g_mutex, portMAX_DELAY); }
  ~Lock() { xSemaphoreGive(g_mutex); }
};

void randomHex(char* out) {
  // esp_random() はWiFi動作中はハードウェア乱数になる
  for (size_t i = 0; i < TOKEN_BYTES; i++) {
    snprintf(out + i * 2, 3, "%02x", (unsigned)(esp_random() & 0xFF));
  }
  out[HEX_LEN] = '\0';
}

bool constantTimeEquals(const char* a, const char* b, size_t n) {
  uint8_t diff = 0;
  for (size_t i = 0; i < n; i++) diff |= (uint8_t)a[i] ^ (uint8_t)b[i];
  return diff == 0;
}

bool elapsed(uint32_t since, uint32_t ttl) { return millis() - since >= ttl; }

void rotateLocked() {
  randomHex(g_token);
  g_tokenMs = millis();
}

bool lockedLocked() {
  if (g_locked && (int32_t)(g_lockUntil - millis()) > 0) return true;
  g_locked = false;
  return false;
}

void recordBadLocked() {
  uint32_t now = millis();
  if (now - g_badStart > BAD_WINDOW_MS) {
    g_badStart = now;
    g_bad = 0;
  }
  if (++g_bad >= BAD_LIMIT) {
    g_locked = true;
    g_lockUntil = now + LOCK_MS;
    g_bad = 0;
  }
}

String extractSid(const String& header) {
  int i = 0;
  while (i < (int)header.length()) {
    while (i < (int)header.length() && header[i] == ' ') i++;
    int end = header.indexOf(';', i);
    if (end < 0) end = header.length();
    if (header.substring(i, i + 4) == "sid=") return header.substring(i + 4, end);
    i = end + 1;
  }
  return String();
}

}  // namespace

namespace auth {

void begin() {
  if (!g_mutex) g_mutex = xSemaphoreCreateMutex();
  Lock l;
  for (auto& s : g_slots) s.used = false;
  rotateLocked();
}

void tick() {
  Lock l;
  if (elapsed(g_tokenMs, TOKEN_TTL_MS)) rotateLocked();
}

String token() {
  Lock l;
  return String(g_token);
}

uint32_t tokenRemainingSec() {
  Lock l;
  uint32_t used = millis() - g_tokenMs;
  return used >= TOKEN_TTL_MS ? 0 : (TOKEN_TTL_MS - used) / 1000;
}

bool consumeToken(const String& token, String& sidOut) {
  Lock l;
  if (lockedLocked()) return false;
  if (token.length() != HEX_LEN || elapsed(g_tokenMs, TOKEN_TTL_MS) ||
      !constantTimeEquals(token.c_str(), g_token, HEX_LEN)) {
    recordBadLocked();
    return false;
  }
  rotateLocked();  // 一度使ったトークンはすぐ無効にし、新しいQRを出す

  // 空き、期限切れ、または一番古いスロットを使う
  int pick = -1;
  for (int i = 0; i < SLOTS; i++) {
    if (!g_slots[i].used || elapsed(g_slots[i].issuedMs, COOKIE_TTL_MS)) {
      pick = i;
      break;
    }
  }
  if (pick < 0) {
    pick = 0;
    for (int i = 1; i < SLOTS; i++) {
      if (millis() - g_slots[i].issuedMs > millis() - g_slots[pick].issuedMs) pick = i;
    }
  }
  Slot& s = g_slots[pick];
  randomHex(s.id);
  s.issuedMs = millis();
  s.bytes = 0;
  s.used = true;
  sidOut = String(s.id);
  return true;
}

int checkCookie(const String& cookieHeader) {
  String sid = extractSid(cookieHeader);
  if (sid.length() != HEX_LEN) return -1;
  Lock l;
  for (int i = 0; i < SLOTS; i++) {
    const Slot& s = g_slots[i];
    if (s.used && !elapsed(s.issuedMs, COOKIE_TTL_MS) &&
        constantTimeEquals(sid.c_str(), s.id, HEX_LEN)) {
      return i;
    }
  }
  return -1;
}

size_t remainingBytes(int slot) {
  if (slot < 0 || slot >= SLOTS) return 0;
  Lock l;
  const Slot& s = g_slots[slot];
  if (!s.used || s.bytes >= MAX_BYTES_PER_COOKIE) return 0;
  return MAX_BYTES_PER_COOKIE - s.bytes;
}

void charge(int slot, size_t bytes) {
  if (slot < 0 || slot >= SLOTS) return;
  Lock l;
  Slot& s = g_slots[slot];
  s.bytes += bytes;
}

bool lockedOut() {
  Lock l;
  return lockedLocked();
}

}  // namespace auth

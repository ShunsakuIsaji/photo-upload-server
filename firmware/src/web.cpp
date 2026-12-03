#include "web.h"

#include <ESPAsyncWebServer.h>
#include <esp_system.h>
#include <time.h>

#include <deque>

#include "auth.h"
#include "bus.h"
#include "storage.h"
#include "upload_page.h"

// 注意: ここのハンドラはAsyncTCPタスクで動く。SDのロック待ちを長くしないこと
// （AsyncTCPタスクもウォッチドッグの対象）。

namespace {

constexpr size_t MAX_FILE_BYTES = 15UL * 1024 * 1024;  // 1枚15MB
constexpr uint64_t MIN_FREE_BYTES = 500ULL * 1024 * 1024;  // 空き500MBを切ったら受付停止
constexpr uint32_t STALL_MS = 30000;  // 30秒データが来なければ打ち切る
constexpr size_t RECENT_IDS = 64;  // 再送の重複判定に覚えておくIDの数
constexpr size_t HEAD_LEN = 16;
// Content-Length はmultipartの区切りやヘッダの分だけ写真より大きい。受信前の判定ではこの分を見逃す
constexpr size_t MULTIPART_SLACK = 8192;

enum State : uint8_t {
  ST_NONE = 0,
  ST_RECEIVING,
  ST_DONE,
  ST_DUP,
  ST_AUTH,
  ST_BUSY,
  ST_TYPE,
  ST_SIZE,
  ST_SD,
  ST_BAD,
  ST_QUOTA,
};

// リクエストごとの状態。ライブラリが free() するので malloc で確保する（POD限定）
struct ReqState {
  uint8_t state;
  int8_t slot;
};

// 受信中のアップロード（同時に受け付けるのは1枚だけ）
struct Upload {
  AsyncWebServerRequest* owner = nullptr;
  File file;
  bool opened = false;
  String partPath;
  String finalPath;
  String id;
  size_t written = 0;
  size_t expected = 0;
  size_t limit = 0;  // この写真に書いてよい最大バイト数（1枚の上限とCookieの残りの小さい方）
  bool limitIsQuota = false;  // limit がCookieの残りで決まっているか
  uint32_t lastMs = 0;
  uint8_t head[HEAD_LEN];
  size_t headLen = 0;
};

AsyncWebServer* g_server = nullptr;
SemaphoreHandle_t g_upMutex = nullptr;
Upload g_up;
std::deque<String> g_recent;

// ロックの順番は必ず UpLock → bus::Guard（逆順で取る箇所を作らない）
struct UpLock {
  UpLock() { xSemaphoreTake(g_upMutex, portMAX_DELAY); }
  ~UpLock() { xSemaphoreGive(g_upMutex); }
};

ReqState* stateOf(AsyncWebServerRequest* r) {
  if (!r->_tempObject) {
    auto* s = static_cast<ReqState*>(malloc(sizeof(ReqState)));
    if (!s) return nullptr;
    s->state = ST_NONE;
    s->slot = -1;
    r->_tempObject = s;
  }
  return static_cast<ReqState*>(r->_tempObject);
}

String cookieOf(AsyncWebServerRequest* r) {
  return r->hasHeader("Cookie") ? r->header("Cookie") : String();
}

bool validId(const String& id) {
  if (id.length() < 8 || id.length() > 64) return false;
  for (size_t i = 0; i < id.length(); i++) {
    char c = id[i];
    if (!isalnum((unsigned char)c) && c != '-') return false;
  }
  return true;
}

// 先頭バイト（マジックナンバー）で形式を判定する。拡張子は送信元の名前ではなくここで決める
const char* detectExt(const uint8_t* h, size_t n) {
  if (n >= 3 && h[0] == 0xFF && h[1] == 0xD8 && h[2] == 0xFF) return "jpg";
  static const uint8_t PNG_SIG[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  if (n >= 8 && memcmp(h, PNG_SIG, 8) == 0) return "png";
  if (n >= 12 && memcmp(h + 4, "ftyp", 4) == 0) {
    static const char* BRANDS[] = {"heic", "heix", "hevc", "heim", "heis",
                                   "hevm", "hevs", "mif1", "msf1"};
    for (const char* b : BRANDS) {
      if (memcmp(h + 8, b, 4) == 0) return "heic";
    }
  }
  return nullptr;
}

String makeBaseName() {
  char ts[24];
  time_t now = time(nullptr);
  struct tm tm;
  if (now > 1704067200 && localtime_r(&now, &tm)) {  // 2024年以降なら時刻が合っている
    strftime(ts, sizeof ts, "%Y%m%d-%H%M%S", &tm);
  } else {
    snprintf(ts, sizeof ts, "notime-%08lu", (unsigned long)(millis() / 1000));
  }
  char rnd[9];
  snprintf(rnd, sizeof rnd, "%08x", (unsigned)esp_random());
  return String(ts) + "-" + rnd;
}

bool isRecentLocked(const String& id) {
  for (const auto& r : g_recent) {
    if (r == id) return true;
  }
  return false;
}

void rememberLocked(const String& id) {
  g_recent.push_back(id);
  while (g_recent.size() > RECENT_IDS) g_recent.pop_front();
}

// 受信中のアップロードを捨てる（.part を消す）。UpLock を持った状態で呼ぶ
void abortLocked() {
  if (!g_up.owner) return;
  if (g_up.opened) {
    bus::Guard g(5000);
    g_up.file.close();
    if (g.ok()) storage::fs().remove(g_up.partPath);  // 消せなくても起動時に掃除される
  }
  g_up = Upload();
}

bool openLocked(const char* ext) {
  String base = String(storage::INBOX) + "/" + makeBaseName() + "." + ext;
  g_up.finalPath = base;
  g_up.partPath = base + ".part";
  bus::Guard g(3000);
  if (!g.ok()) return false;
  g_up.file = storage::fs().open(g_up.partPath, FILE_WRITE);
  g_up.opened = (bool)g_up.file;
  return g_up.opened;
}

bool writeLocked(const uint8_t* data, size_t len) {
  if (len == 0) return true;
  bus::Guard g(3000);
  if (!g.ok()) return false;
  size_t w = g_up.file.write(data, len);
  if (w != len) return false;
  g_up.written += len;
  storage::adjustFree(-(int64_t)len);
  return true;
}

bool finishLocked() {
  bus::Guard g(5000);
  if (!g.ok()) return false;
  g_up.file.close();
  if (!storage::fs().rename(g_up.partPath, g_up.finalPath)) {
    storage::fs().remove(g_up.partPath);
    return false;
  }
  return true;
}

uint8_t beginUpload(AsyncWebServerRequest* r, ReqState* s) {
  int slot = auth::checkCookie(cookieOf(r));
  if (slot < 0) return ST_AUTH;
  s->slot = (int8_t)slot;

  String id = r->hasHeader("X-Upload-Id") ? r->header("X-Upload-Id") : String();
  if (!validId(id)) return ST_BAD;
  if (r->contentLength() > MAX_FILE_BYTES + MULTIPART_SLACK) return ST_SIZE;
  size_t remain = auth::remainingBytes(slot);
  // ページ側で送る前に確かめているので、ここに来るのはページを通さず送られたときだけ
  if (r->contentLength() > remain + MULTIPART_SLACK) return ST_QUOTA;
  if (!storage::ready() || storage::freeBytes() < MIN_FREE_BYTES + r->contentLength()) {
    return ST_SD;
  }

  UpLock l;
  if (isRecentLocked(id)) return ST_DUP;  // 通信が切れて再送された写真
  if (g_up.owner) return ST_BUSY;
  g_up = Upload();
  g_up.owner = r;
  g_up.id = id;
  g_up.expected = r->contentLength();
  g_up.limitIsQuota = remain < MAX_FILE_BYTES;
  g_up.limit = g_up.limitIsQuota ? remain : MAX_FILE_BYTES;
  g_up.lastMs = millis();
  r->onDisconnect([r]() {
    UpLock l2;
    if (g_up.owner == r) abortLocked();
  });
  return ST_RECEIVING;
}

void onUpload(AsyncWebServerRequest* r, const String&, size_t index, uint8_t* data,
              size_t len, bool final) {
  ReqState* s = stateOf(r);
  if (!s) return;
  if (index == 0 && s->state == ST_NONE) {
    s->state = beginUpload(r, s);
  }
  if (s->state != ST_RECEIVING) return;  // 拒否済みなら残りのデータは読み捨てる

  UpLock l;
  if (g_up.owner != r) {  // 止まっていたため打ち切られた
    s->state = ST_BAD;
    return;
  }
  g_up.lastMs = millis();

  // Content-Length が偽りでも、実際に書いた量で上限を守る
  // 先頭バイトはファイルを開いた時点で written に含まれる
  size_t have = g_up.written + (g_up.opened ? 0 : g_up.headLen);
  if (have + len > g_up.limit) {
    bool quota = g_up.limitIsQuota;
    abortLocked();
    s->state = quota ? ST_QUOTA : ST_SIZE;
    return;
  }

  size_t offset = 0;
  if (!g_up.opened) {
    // 形式を判定できるだけの先頭バイトが集まるまで溜める
    size_t take = min(len, HEAD_LEN - g_up.headLen);
    memcpy(g_up.head + g_up.headLen, data, take);
    g_up.headLen += take;
    offset = take;
    if (g_up.headLen < 12 && !final) return;

    const char* ext = detectExt(g_up.head, g_up.headLen);
    if (!ext) {
      abortLocked();
      s->state = ST_TYPE;
      return;
    }
    if (!openLocked(ext) || !writeLocked(g_up.head, g_up.headLen)) {
      abortLocked();
      s->state = ST_SD;
      return;
    }
  }

  if (!writeLocked(data + offset, len - offset)) {
    abortLocked();
    s->state = ST_SD;
    return;
  }

  if (final) {
    if (!finishLocked()) {
      g_up = Upload();
      s->state = ST_SD;
      return;
    }
    rememberLocked(g_up.id);
    auth::charge(s->slot, g_up.written);
    storage::adjustPending(+1);
    g_up = Upload();
    s->state = ST_DONE;
  }
}

void onUploadDone(AsyncWebServerRequest* r) {
  auto* s = static_cast<ReqState*>(r->_tempObject);
  uint8_t st = s ? s->state : ST_NONE;
  if (st == ST_RECEIVING) {  // 最後のデータが来ないまま終わった
    UpLock l;
    if (g_up.owner == r) abortLocked();
    st = ST_BAD;
  }
  if (st == ST_NONE) {  // ファイルが付いていなかった
    st = auth::checkCookie(cookieOf(r)) >= 0 ? ST_BAD : ST_AUTH;
  }

  int code;
  const char* body;
  switch (st) {
    case ST_DONE: code = 200; body = "\"ok\":true"; break;
    case ST_DUP: code = 200; body = "\"ok\":true,\"dup\":true"; break;
    case ST_AUTH: code = 403; body = "\"ok\":false,\"error\":\"auth\""; break;
    case ST_BUSY: code = 503; body = "\"ok\":false,\"error\":\"busy\""; break;
    case ST_TYPE: code = 415; body = "\"ok\":false,\"error\":\"type\""; break;
    case ST_SIZE: code = 413; body = "\"ok\":false,\"error\":\"size\""; break;
    case ST_QUOTA: code = 413; body = "\"ok\":false,\"error\":\"quota\""; break;
    case ST_SD: code = 507; body = "\"ok\":false,\"error\":\"sd\""; break;
    default: code = 400; body = "\"ok\":false,\"error\":\"bad\""; break;
  }
  // ページが残り容量の表示を更新できるよう、Cookieが有効なら残りを添える
  String json = String("{") + body;
  int slot = s && s->slot >= 0 ? s->slot : auth::checkCookie(cookieOf(r));
  if (slot >= 0) json += ",\"remain\":" + String((unsigned long)auth::remainingBytes(slot));
  json += "}";
  AsyncWebServerResponse* res = r->beginResponse(code, "application/json", json);
  res->addHeader("Cache-Control", "no-store");
  if (st == ST_BUSY) res->addHeader("Retry-After", "2");
  r->send(res);
}

void sendPage(AsyncWebServerRequest* r, const String& newSid) {
  AsyncWebServerResponse* res = r->beginResponse(200, "text/html; charset=utf-8", UPLOAD_PAGE);
  res->addHeader("Cache-Control", "no-store");
  if (newSid.length()) {
    res->addHeader("Set-Cookie",
                   "sid=" + newSid + "; Max-Age=3600; Path=/; HttpOnly; SameSite=Strict");
  }
  r->send(res);
}

// 送れる残り容量。ページを開いたときに読む
void onQuota(AsyncWebServerRequest* r) {
  int slot = auth::checkCookie(cookieOf(r));
  String json;
  int code = 200;
  if (slot < 0) {
    code = 403;
    json = "{\"ok\":false,\"error\":\"auth\"}";
  } else {
    json = "{\"ok\":true,\"remain\":" + String((unsigned long)auth::remainingBytes(slot)) +
           ",\"limit\":" + String((unsigned long)auth::MAX_BYTES_PER_COOKIE) +
           ",\"maxFile\":" + String((unsigned long)MAX_FILE_BYTES) + "}";
  }
  AsyncWebServerResponse* res = r->beginResponse(code, "application/json", json);
  res->addHeader("Cache-Control", "no-store");
  r->send(res);
}

void onIndex(AsyncWebServerRequest* r) {
  // すでに有効なCookieがあれば（再読み込みなど）そのまま画面を返す
  if (auth::checkCookie(cookieOf(r)) >= 0) {
    sendPage(r, String());
    return;
  }
  // トークンが要るのはここだけ
  String t = r->hasParam("t") ? r->getParam("t")->value() : String();
  String sid;
  if (t.length() && auth::consumeToken(t, sid)) {
    sendPage(r, sid);
    return;
  }
  AsyncWebServerResponse* res = r->beginResponse(403, "text/html; charset=utf-8", DENIED_PAGE);
  res->addHeader("Cache-Control", "no-store");
  r->send(res);
}

}  // namespace

namespace web {

void begin(uint16_t port) {
  if (!g_upMutex) g_upMutex = xSemaphoreCreateMutex();
  g_server = new AsyncWebServer(port);
  g_server->on("/", HTTP_GET, onIndex);
  g_server->on("/upload", HTTP_POST, onUploadDone, onUpload);
  g_server->on("/quota", HTTP_GET, onQuota);
  g_server->onNotFound([](AsyncWebServerRequest* r) { r->send(404, "text/plain", "Not Found"); });
  g_server->begin();
}

void poll() {
  UpLock l;
  if (g_up.owner && millis() - g_up.lastMs > STALL_MS) abortLocked();
}

bool uploading() {
  UpLock l;
  return g_up.owner != nullptr;
}

uint8_t progressPercent() {
  UpLock l;
  if (!g_up.owner || g_up.expected == 0) return 0;
  size_t done = g_up.written + (g_up.opened ? 0 : g_up.headLen);
  uint32_t pct = (uint32_t)((uint64_t)done * 100 / g_up.expected);
  return pct > 100 ? 100 : (uint8_t)pct;
}

}  // namespace web

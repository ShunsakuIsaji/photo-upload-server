#include "app_config.h"

#include <ArduinoJson.h>
#include <Preferences.h>

#include "bus.h"
#include "storage.h"

namespace {
constexpr const char* CONFIG_PATH = "/config.json";
constexpr const char* NVS_NS = "pus";
constexpr const char* NVS_KEY_PASS = "pass";
}  // namespace

namespace config {

bool load(AppConfig& out) {
  JsonDocument doc;
  {
    bus::Guard g(5000);
    if (!g.ok() || !storage::ready()) return false;
    File f = storage::fs().open(CONFIG_PATH, FILE_READ);
    if (!f) return false;
    DeserializationError err = deserializeJson(doc, f);
    f.close();
    if (err) return false;
  }

  out.ssid = doc["ssid"] | "";
  out.password = doc["password"] | "";
  out.port = doc["port"] | 80;
  out.ntp = doc["ntp"] | "ntp.nict.jp";
  out.tz = doc["tz"] | "JST-9";
  if (out.ssid.isEmpty()) return false;

  Preferences prefs;
  prefs.begin(NVS_NS, false);
  String newPass = doc["passphrase"] | "";
  if (newPass.length() > 0) {
    prefs.putString(NVS_KEY_PASS, newPass);
    // SDを抜かれてもパスフレーズが読まれないよう、config.json からは消す
    doc.remove("passphrase");
    bus::Guard g(5000);
    if (g.ok()) {
      File f = storage::fs().open(CONFIG_PATH, FILE_WRITE);
      if (f) {
        serializeJsonPretty(doc, f);
        f.close();
      }
    }
  }
  out.passphrase = prefs.getString(NVS_KEY_PASS, "");
  prefs.end();
  return true;
}

}  // namespace config

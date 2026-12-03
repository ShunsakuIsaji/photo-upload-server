#pragma once
#include <Arduino.h>

namespace display {

struct Status {
  String url;        // QRにするURL。空なら leftMessage を出す
  String leftMessage;
  uint32_t remainSec = 0;
  int pending = 0;
  bool uploading = false;
  uint8_t progress = 0;
  bool wifi = false;
  bool sd = false;
  bool usbLocked = false;
  bool noPassphrase = false;
};

void begin();
void message(const String& line1, const String& line2 = String());
void refresh(const Status& s);

}  // namespace display

#pragma once
#include <Arduino.h>

namespace web {

void begin(uint16_t port);
void poll();  // loopから呼ぶ。止まったアップロードを打ち切る

bool uploading();
uint8_t progressPercent();

}  // namespace web

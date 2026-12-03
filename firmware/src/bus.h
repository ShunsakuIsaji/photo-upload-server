#pragma once
#include <Arduino.h>

// CoreS3ではSDカードと画面が同じSPIバスを共有している。
// WiFi受信（AsyncTCPタスク）とUSB転送・画面更新（loopタスク）が同時に触ると
// ファイルや画面が壊れるため、SDと画面へのアクセスはすべてこのロックで直列化する。
// 保持時間は短く（1回の読み書き単位で）すること。
namespace bus {

void init();
bool lock(uint32_t timeoutMs);
void unlock();

class Guard {
 public:
  explicit Guard(uint32_t timeoutMs = 2000) : ok_(lock(timeoutMs)) {}
  ~Guard() {
    if (ok_) unlock();
  }
  bool ok() const { return ok_; }
  Guard(const Guard&) = delete;
  Guard& operator=(const Guard&) = delete;

 private:
  bool ok_;
};

}  // namespace bus

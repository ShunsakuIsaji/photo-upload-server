#pragma once
#include <Arduino.h>
#include <FS.h>

#include <vector>

// SDカード（/inbox）の管理。fs() を使うときは呼び出し側で bus::Guard を取ること。
namespace storage {

constexpr const char* INBOX = "/inbox";

struct Entry {
  String name;
  size_t size;
};

bool begin();         // SDを初期化し /inbox を用意する
String lastError();   // begin() が失敗した理由（画面に出す用）
bool ready();
fs::FS& fs();
void cleanupParts();  // 起動時に、書きかけの .part を消して未取り込み枚数を数える
bool list(std::vector<Entry>& out);  // 取り込み待ちの一覧（.part は含めない）

uint64_t freeBytes();  // 空き容量（起動時に計測し、以後は増減で追跡）
void adjustFree(int64_t delta);
int pendingCount();  // 未取り込み枚数
void adjustPending(int delta);

}  // namespace storage

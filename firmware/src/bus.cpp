#include "bus.h"

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

namespace {
SemaphoreHandle_t g_mutex = nullptr;
}

namespace bus {

void init() {
  if (!g_mutex) g_mutex = xSemaphoreCreateRecursiveMutex();
}

bool lock(uint32_t timeoutMs) {
  return g_mutex && xSemaphoreTakeRecursive(g_mutex, pdMS_TO_TICKS(timeoutMs)) == pdTRUE;
}

void unlock() { xSemaphoreGiveRecursive(g_mutex); }

}  // namespace bus

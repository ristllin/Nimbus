#pragma once
// Host stand-in: the watchdog's feed, counted.
namespace devfake {
inline int& wdtFeeds() {
  static int n = 0;
  return n;
}
}  // namespace devfake
inline int esp_task_wdt_reset() {
  ++devfake::wdtFeeds();
  return 0;
}

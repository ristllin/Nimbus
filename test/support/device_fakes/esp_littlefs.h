#pragma once
// Host stand-in: the file area is mounted unless a test says otherwise.
namespace devfake {
inline bool& lfsMounted() { static bool on = true; return on; }
}  // namespace devfake
inline bool esp_littlefs_mounted(const char*) { return devfake::lfsMounted(); }

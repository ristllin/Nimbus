// lfs_read_bounce.cpp - littlefs's flash reads through a small buffer in internal memory (lane E2-LAT2; why and how
// much: nimbus/sys/read_bounce.h). The linker hands esp_littlefs's one read function to this file (--wrap in
// platformio.ini, engine 2's envs), so every file on the internal flash gets it and nothing else in the image does.
//
// Which lock: esp_littlefs takes the mounted file system's own recursive mutex (sem_take) around every littlefs call,
// so two tasks (the web page and a turn) are never inside a read together; mounting has the file system to itself.
// Where: always in a task, with the cache on. littlefs and esp_littlefs lie in flash themselves; the cache goes off
// deeper, inside esp_flash_read, which gets a buffer in internal memory from here as it asks.
#if defined(ARDUINO) && defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
#include <esp_memory_utils.h>   // esp_ptr_external_ram

#include "nimbus/sys/read_bounce.h"

namespace {
nimbus::sys::ReadBounce<128> s_bounce;   // littlefs's read size: six of seven reads are one piece, none over kWorth but a file's own bulk
}  // namespace

extern "C" {
struct lfs_config;
int __real_littlefs_esp_part_read(const struct lfs_config* c, uint32_t block, uint32_t off, void* buffer, uint32_t size);

int __wrap_littlefs_esp_part_read(const struct lfs_config* c, uint32_t block, uint32_t off, void* buffer, uint32_t size) {
  if (!esp_ptr_external_ram(buffer)) return __real_littlefs_esp_part_read(c, block, off, buffer, size);
  return s_bounce.read(off, buffer, size, [&](uint32_t at, void* to, size_t n) {
    return __real_littlefs_esp_part_read(c, block, at, to, static_cast<uint32_t>(n));
  });
}
}
#endif

#include "fs_atomic.h"

#include <Arduino.h>
#include <LittleFS.h>
#include <esp_littlefs.h>   // esp_littlefs_mounted - no file-system walk

#include "../sys/agent_log.h"
#include "memory_subsystem.h"   // erasing() - the factory-sweep write barrier

namespace agent {

// memory::begin() mounts LittleFS with LittleFS.begin()'s default partition label
// (memory_subsystem.cpp kLfsPartitionLabel).
bool flashMounted() { return esp_littlefs_mounted("spiffs"); }

bool readSmallFile(fs::FS& fs, const char* path, std::string& out, size_t max) {
  if (!fs.exists(path)) return false;   // no open() error line for a file that is not there
  File f = fs.open(path, "r");
  if (!f || f.size() > max) return false;
  out.resize(f.size());
  out.resize(f.read(reinterpret_cast<uint8_t*>(&out[0]), out.size()));
  f.close();
  return true;
}

bool readSmallFile(const char* path, std::string& out, size_t max) { return readSmallFile(LittleFS, path, out, max); }

std::string readSmallFile(const char* path) {
  std::string out;
  readSmallFile(path, out);
  return out;
}

// Write a whole small blob so that a power loss can never leave a TRUNCATED one.
//
// Losing power in the truncate window used to cost the device every chat's fold
// summary, or - since v3.7.0 - every tenant's role, which is worse: a device with no
// admin row is a device nobody can administer. The short write is also reported
// rather than silently accepted; a full filesystem previously looked exactly like a
// successful save.
bool writeFileAtomic(const char* path, const std::string& blob, const char* tag,
                     bool logFailure) {
  return writeFileAtomic(path, blob.data(), blob.size(), tag, logFailure);
}

bool writeFileAtomic(const char* path, const char* data, size_t size, const char* tag, bool logFailure) {
  // Factory-erase barrier (release-gate finding 2026-10-04): a persist racing the
  // sweep would recreate tenants/chatsum/orchmem after /data was erased, handing
  // the next owner the old RBAC table. Refusing here is safe: on the success path
  // the device restarts into an empty store, and on the refusal path the caller's
  // in-RAM state persists again on the next normal mutation.
  if (agent::memory::erasing()) return false;
  if (!flashMounted()) {
    if (logFailure) alogf("%s: not saved - internal storage is not mounted", tag);
    return false;
  }
  std::string tmp = std::string(path) + ".tmp";
  {
    File f = LittleFS.open(tmp.c_str(), FILE_WRITE);
    if (!f) {
      if (logFailure) alogf("%s: LittleFS open failed", tag);
      return false;
    }
    const size_t n = f.write((const uint8_t*)data, size);
    f.close();
    if (n != size) {
      if (logFailure)
        alogf("%s: short write %u/%u - keeping the previous copy", tag, (unsigned)n,
              (unsigned)size);
      LittleFS.remove(tmp.c_str());
      return false;
    }
  }
  // NO remove-before-rename. littlefs's rename commits over an existing target
  // as part of the same operation, so removing first only opens a window where
  // the file is ABSENT - strictly worse than the truncate it replaced. For
  // tenants.txt that window is a security hole: a crash inside it leaves no
  // table, adoptLegacy rebuilds from the allowlist, and a revoked chat comes
  // back as a User.
  if (!LittleFS.rename(tmp.c_str(), path)) {
    if (logFailure) alogf("%s: rename failed", tag);
    LittleFS.remove(tmp.c_str());
    return false;
  }
  return true;
}

}  // namespace agent

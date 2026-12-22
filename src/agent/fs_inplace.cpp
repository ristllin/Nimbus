// overwriteFileWhole (fs_atomic.h): a small file changed every turn, overwritten where it is (lane E2-LAT2).
//
// writeFileAtomic makes a ".tmp" and renames it: the create, the open's own sync, the content and the rename are four
// commits into the directory's log, and each reads that log again and again. This is two: the open's own sync (the old
// content with a new time) and the content. littlefs does not need the detour: a file's new content lives in the open
// handle and in blocks nothing points to until the handle is synced, and that sync is ONE commit, so a cut before it
// leaves the old content whole and a cut after it the new. Two things would break that, and this function does neither:
// O_TRUNC (esp_littlefs syncs right after the open, which would store an empty file first) and O_CREAT (it stores an
// empty file too: a file that is not there yet goes the old way). A write or a sync that fails marks the handle, and
// littlefs drops a marked handle's changes at the close: the old content stays. A sync does not look at that mark, so
// none follows a write that failed: it would store what is there, an empty or a cut file.
//
// Proved on the exact library (littlefs 2.11 in esp_littlefs 1.22.1, the core's settings) by cutting the power at every
// flash operation, the moves of a worn directory block included: lane E2-LAT2, evidence/powercut.
#include "fs_atomic.h"

#include <Arduino.h>
#include <fcntl.h>
#include <unistd.h>

#include <cerrno>

#include "../sys/agent_log.h"
#include "memory_subsystem.h"   // erasing() - the factory-sweep write barrier

namespace agent {

namespace {
#if defined(NIMBUS_NATIVE)
std::string mounted(const char* path) { return inPlaceRoot() + path; }   // the host tests' directory
#else
std::string mounted(const char* path) { return std::string("/littlefs") + path; }   // LittleFS.begin()'s mount point
#endif

// The open file's content becomes `blob`, stored at the sync. False: nothing was stored, the old content stays. The
// sync is not left to the close: esp_littlefs keeps the descriptor (0.7 KB, and the file cannot be deleted until a
// restart) when a close fails, and after a failed write or a sync, good or failed, the close has nothing left to store.
bool replaceAndClose(int fd, const std::string& blob) {
  const bool wrote = ::ftruncate(fd, 0) == 0 && ::write(fd, blob.data(), blob.size()) == (ssize_t)blob.size();
  const bool synced = wrote && ::fsync(fd) == 0;
  const bool closed = ::close(fd) == 0;
  return synced && closed;
}
}  // namespace

#if defined(ARDUINO) && !(defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
// The earlier engine keeps its writes as they were.
bool overwriteFileWhole(const char* path, const std::string& blob, const char* tag, bool logFailure) {
  return writeFileAtomic(path, blob, tag, logFailure);
}
#else
bool overwriteFileWhole(const char* path, const std::string& blob, const char* tag, bool logFailure) {
  if (agent::memory::erasing()) return false;   // as writeFileAtomic: a sweep is erasing the store
  const int fd = flashMounted() ? ::open(mounted(path).c_str(), O_RDWR) : -1;
  if (fd < 0) return writeFileAtomic(path, blob, tag, logFailure);   // not there yet, or not mounted (it says so)
  if (replaceAndClose(fd, blob)) return true;
  if (logFailure) alogf("%s: write of %u B failed - keeping the previous copy", tag, (unsigned)blob.size());
  return false;
}
#endif

}  // namespace agent

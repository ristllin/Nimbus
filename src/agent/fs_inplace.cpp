// overwriteFileWhole (fs_atomic.h): a small file changed every turn, overwritten in one commit (lane E2-LAT2).
//
// writeFileAtomic makes a ".tmp" and renames it: a create, the open's own sync, the content and the rename are four to
// five commits into the directory's log, and each reads that log again and again. littlefs does not need the detour: a
// file's new content lives in the open handle and in blocks nothing points to until the handle is synced or closed, and
// that sync is ONE commit, so a cut before it leaves the old content whole and a cut after it the new. Two things would
// break that, and this function does neither: O_TRUNC (esp_littlefs syncs right after the open, which would store an
// empty file first) and O_CREAT (it stores an empty file too: a file that is not there yet goes the old way).
// A write that fails marks the handle, and littlefs drops a marked handle's changes at the close: the old content stays.
//
// Proved on the exact library (littlefs 2.11 in esp_littlefs 1.22.1, the core's settings) by cutting the power at every
// flash operation: lane E2-LAT2, evidence/powercut.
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

// The open file's content becomes `blob`, stored at the close. False: nothing was stored, the old content stays.
bool replaceAndClose(int fd, const std::string& blob) {
  const bool wrote = ::ftruncate(fd, 0) == 0 && ::write(fd, blob.data(), blob.size()) == (ssize_t)blob.size();
  const bool closed = ::close(fd) == 0;
  return wrote && closed;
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

#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

// fs_atomic - the one LittleFS whole-file writer that a power loss can never leave
// truncated (moved here from orch_persist.cpp so the usage files share it).
//
// LittleFS FILE_WRITE truncates on open, so the previous content is gone the instant
// the file is opened and only reappears if every byte lands. writeFileAtomic writes a
// sibling ".tmp" and renames it over the target, so a reader sees either the old blob
// or the new one, never a torn half. A short write or a failed rename is reported
// (false) and the previous copy stays.
//
// Factory-erase barrier: while agent::memory::erasing() is set the write is refused,
// so a persist racing the sweep cannot recreate a file after /data was erased.

namespace fs {
class FS;
}

namespace agent {

// Is the internal file area (LittleFS) mounted? It is not in Notifier mode, while a
// factory reset scrubs it, or if the mount failed at boot. Cheap (no file-system walk);
// safe from any task.
bool flashMounted();

// A small text file, whole (lane E2-ASK1: one reader, where each store had its own copy). False, `out` as it was: the file
// is not there, does not open, or is larger than `max` (not one of ours). Without a file system: the internal flash's; the
// last form reads all three as "". On the card the caller holds memory::Lock.
bool readSmallFile(fs::FS& fs, const char* path, std::string& out, size_t max = SIZE_MAX);
bool readSmallFile(const char* path, std::string& out, size_t max = SIZE_MAX);
std::string readSmallFile(const char* path);

// Refused at once (false, one log line) when the file area is not mounted, so a caller
// on an unmounted store fails fast instead of logging a file-system error per call.
// `tag` names the file in the log line. `logFailure` = false keeps a refusal silent
// (a per-turn writer rate-limits its own log line instead of one per turn).
bool writeFileAtomic(const char* path, const std::string& blob, const char* tag,
                     bool logFailure = true);
// The same for a buffer the caller holds (lane E2-PRC2: the price file stays in its PSRAM buffer).
bool writeFileAtomic(const char* path, const char* data, size_t n, const char* tag, bool logFailure = true);

// The same promise for the small files every turn changes (the usage figures, the limits file, the reply check's
// counts), at half of the commits: the file is overwritten where it is, its content in one commit (lane E2-LAT2,
// fs_inplace.cpp says why that is safe). A file that is not there yet is written by writeFileAtomic. Only for a file
// whose readers and writers share one lock or one task: a reader that holds it open meanwhile could read on into
// blocks that are free again.
bool overwriteFileWhole(const char* path, const std::string& blob, const char* tag, bool logFailure = true);
#if defined(NIMBUS_NATIVE)
std::string inPlaceRoot();   // a host test names its directory
#endif

}  // namespace agent

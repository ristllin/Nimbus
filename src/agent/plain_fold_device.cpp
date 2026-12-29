// The device binding of the engine-2 compaction driver (declared in plain/compact.h, lane RB-C2).
#include "nimbus/harness/plain/compact.h"

#include <LittleFS.h>

#include "fs_atomic.h"

namespace agent {

namespace {

const char kCompactCtlPath[] = "/data/compact_ctl.txt";

plain::TextIO textIO(const char* path, const char* tag) {
  plain::TextIO io;
  io.load = [path] { return readSmallFile(path); };
  io.save = [path, tag](const std::string& text) { return writeFileAtomic(path, text, tag); };
  return io;
}

}  // namespace

plain::TextIO deviceCompactCtlIO() { return textIO(kCompactCtlPath, "compact_ctl"); }

}  // namespace agent

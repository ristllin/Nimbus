#pragma once
// app_log.h - what the device keeps about the tools of connected apps (lane E2-ASK1). Three things:
//  - per tool server the checksum of the tool list it had when the owner's approval was first used, so that a list that
//    changed later is known (mcp_client.h toolListSum);
//  - how often a tool that changes something, or does not say, ran in a turn that had already read outside content: by
//    day, app and tool, for 30 days. Never what was read or sent: no content, no address, no argument;
//  - what each server says of each of its tools (ToolMark), read anew at every start and not in the file.
// Each is held as text, a line a row, the way the file and the page have it: small code for a small record.
// Pure and host-tested; src/agent/app_log_store.h holds the device's one, its lock and its file.
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "nimbus/orch/mcp_client.h"   // ToolDef

namespace nimbus {
namespace orch {

struct AppLog {
  static constexpr size_t kMaxBytes = 4096;    // of the file: the oldest counts go first
  static constexpr uint32_t kKeepDays = 30;

  // The file: "@<server> <checksum>", and "<day> <number> <server>__<tool> <c|n>", the last counted at the end; c = changes
  // something, n = does not say. `day`: days since 1970 by the local clock, 0 = the clock was not set. A name is cut to 48
  // bytes for a server and 64 for a tool; what is no plain letter, digit or sign in it reads as '_'.
  std::string text;
  bool owed = false;   // the file on flash does not hold `text`
  std::string says;    // " <server>__<tool> <r|c|n>", r = only reads: of every server whose list was read since the start

  void wholeLines();   // at the start, of the file just read: drops what follows its last whole line
  // The list `server` has now, and its checksum. True: another than the one kept, which stays until the approval goes.
  bool listRead(const char* server, const std::vector<mcp::ToolDef>& tools, const std::string& sum);
  void forget(const char* server);   // its approval is gone
  // One more call. A tool the server says only reads is not counted. `server` null: the provider ran it, `tool` is
  // "<connector>__<tool>", and nothing says what it does.
  void ran(uint32_t day, const char* server, const char* tool);
  void trim(uint32_t today);   // drops the counts over their time
};

}  // namespace orch
}  // namespace nimbus

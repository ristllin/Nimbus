#pragma once
// app_log.h - what the device keeps about the tools of connected apps (lane E2-ASK1). Three things:
//  - per tool server the checksum of the tool list it had when the owner's approval was first used, so that a list that
//    changed later is known (mcp_client.h toolListSum). It ends with that approval: one given anew has none until the
//    server's list is read again;
//  - how often a tool that changes something, or does not say, ran in a turn that had already read outside content: by
//    day, app and tool, for up to 30 days. Never what was read or sent: no content, no address, no argument;
//  - what each server said of each of its tools when its list was read last (ToolMark), in a file of its own: a start knows at
//    once which tools only read, so an AI provider gets the same list of tools as before it (v6.6.0).
// Each is held as text, a line a row, the way the file and the page have it: small code for a small record.
// Pure and host-tested; src/agent/app_log_store.h holds the device's one, its lock and its file.
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "nimbus/orch/connectors_wire.h"   // ConnectorInfo
#include "nimbus/orch/mcp_client.h"        // ToolDef

namespace nimbus {
namespace orch {

struct AppLog {
  static constexpr size_t kMaxBytes = 8192;    // of the file: the oldest counts go first
  static constexpr uint32_t kKeepDays = 30;

  // The file: "@<server> <checksum>," and after it a short checksum of the name of each tool that only reads by that list,
  // with commas between them (E2-ASK2), then ";" and a shorter one of each tool as a whole, in the list's order, so that a card can
  // name what is new; and "<day> <number> <server>__<tool> <c|n>", the last counted at the end; c = changes
  // something, n = does not say. `day`: days since 1970 by the local clock, 0 = the clock was not set; such a row gets the day
  // the clock is known on (trim). A name is cut to 48 bytes for a server and 64 for a tool; what is no plain letter, digit or
  // sign in it reads as '_'.
  std::string text;
  bool owed = false;   // the file on flash does not hold `text`
  // " <server>__<tool> <r|c|n>", r = only reads: of every server whose list was read. " <server>__ n": its list was read and is
  // empty.
  std::string says;
  std::string lists;   // the list each server had when it was read last (lane E2-ASK2), a row as in `text`
  bool toolsOwed = false;   // the second file does not hold `lists` and `says`
  // The second file: `lists`, then `says` (every row of the one begins with '@', of the other with a blank). One too large is
  // kept empty: then a start reads the lists anew, as before.
  static constexpr size_t kMaxToolsBytes = 32768;
  static constexpr char kToolsFile[] = "app_tools.txt";   // beside the first one
  std::string tools() const { return lists.size() + says.size() > kMaxToolsBytes ? std::string() : lists + says; }

  // The two files as they were read. Calls counted before that are kept; nothing else may have been noted yet.
  void load(const std::string& file, const std::string& tools);
  // The list `server` has now, and its checksum. True: another than the one kept, which stays until the approval goes. In such
  // a list a tool that says it only reads and did not say so in the one approved counts as one that does not say (E2-ASK2).
  bool listRead(const char* server, const std::vector<mcp::ToolDef>& tools, const std::string& sum);
  // The connectors as they are stored now: forgets what it kept of every server that has no approval (any more).
  void approvals(const std::vector<ConnectorInfo>& now);
  void forget(const char* server);        // nothing of it is kept: the list it has then is the approved one
  // The owner's yes to another list: the one he was shown (sum()) is the approved one now, with all it says of its tools. It is read
  // anew (known() is false until then), and one that is another again asks again.
  void accept(const char* server);
  bool known(const char* server) const;   // the list `server` had under its approval is kept, and was read since he gave it
  // Lane E2-ASK2. The checksum of the list `server` has now; of the approved one while that is not read; "" with neither.
  std::string sum(const char* server) const;
  // The names of the tools that are new in it, or other ones than in the approved one. None: not known, or some are only gone.
  std::vector<std::string> news(const char* server) const;
  // Its list was read, and is another one than the owner approved.
  bool changed(const char* server) const;
  bool anyChanged() const;   // ... of any server
  std::string otherList(const char* server) const;   // ... of this one, else of which first ("": of none)
  // What it says of its tool, by the app's own name for it: 'r' only reads, 'c' changes something, 'n' does not say or is not in the
  // list; two names that read alike: never the mildest.
  char mark(const char* server, const char* tool) const;
  // By the name Nimbus gave the tool (mcp::namespacedTool: the app's "Find-Page" is find_page), as the rails ask: does it only read, and
  // did the owner let it run without asking (`ticked`: names as in `says`)? Two of one app that get the same name: when both do.
  bool reads(const char* server, const char* tool) const;
  bool lets(const char* server, const char* tool, const std::vector<std::string>& ticked) const;
  // Was its list read, and the tools of it that only read, in its own order.
  bool reading(const char* server, std::vector<std::string>& out) const;
  // Lane E2-CURH. The names of its tools in the list that was read last, in its order; `given`: an AI provider runs those that only
  // read, so without them. For a request made before that list is read again after a start.
  std::vector<std::string> named(const char* server, bool given) const;
  // One more call. A tool the server says only reads is not counted. `server` null: the provider ran it, `tool` is
  // "<connector>__<tool>", and nothing says what it does.
  void ran(uint32_t day, const char* server, const char* tool);
  void trim(uint32_t today);   // drops the counts over their time, and dates those from before the clock was known
};

}  // namespace orch
}  // namespace nimbus

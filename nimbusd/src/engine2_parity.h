#pragma once
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include <ArduinoJson.h>

#include "daemon_config.h"
#include "hosted_apps.h"   // vouched (lane E2-SIGN1)
#include "nimbus/harness/jobs.h"
#include "nimbus/harness/plain/agents.h"         // kAgentsProject, agentReportPath
#include "nimbus/harness/plain/chat_binding.h"   // the binding's owner lines (hostedOwnerLine)
#include "nimbus/harness/plain/history.h"        // FileSearch (scope files)
#include "nimbus/harness/plain/rails.h"          // readsOutsidePath
#include "nimbus/orch/file_tools.h"              // bringsOthersWords
#include "nimbus/orch/mcp_client.h"              // isNamespaced
#include "nimbus/orch/path_rules.h"              // storePathFor
#include "nimbus/orch/place_text.h"              // placed
#include "nimbus/orch/tool_groups.h"             // moreTarget
#include "nimbus/utf8.h"
#include "posix_files.h"
#include "posix_fs.h"
#include "posix_platform.h"   // vclock::steadyMs

// engine2_parity - lane E2-P-HOST2: what the hosted daemon gives engine 2 beside the owner chat, each a
// binding of what engine 1 or the device's engine 2 already does (no second copy of a rule):
//   * the engine choice per instance: <data>/mem/engine.json ({"engine":1|2}) when it holds a valid value,
//     else NIMBUSD_ENGINE (the environment or config.env), else engine 1. The file is written by
//     POST /api/engine and read at start; the way back is engine 1 again over the same volume (engine 2's
//     turns are kept as tagged rows in engine 1's day stream, so engine 1 reads the conversation);
//   * the outside-content mark of a call (the device's file_tools_device.cpp rule): web_search, a read
//     or listing under inbox/, chat/ or agents/ (plain::readsOutsidePath), or another person's file, called
//     by its name or through more (reachedCall);
//   * search scope files (the device's files::searchText scan over the one hosted file store);
//   * a sub-agent's brief files and its whole report (the device's readDoc and persistResult);
//   * the binding's owner lines that name the card or the device, in the instance's words;
//   * engine 2's counters for /api/state.
namespace nimbusd {

// ---- the engine choice -----------------------------------------------------------------------
struct EngineChoice {
  int engine = 1;
  std::string from = "default";   // "instance" (mem/engine.json), "env" (NIMBUSD_ENGINE) or "default"
};

inline std::string engineFilePath(const std::string& dataDir) { return dataDir + "/mem/engine.json"; }

// The instance's stored choice; false when there is none or it does not hold 1 or 2.
inline bool readEngineFile(const std::string& dataDir, int& engine) {
  std::string text;
  if (!fsutil::readFile(engineFilePath(dataDir), text)) return false;
  JsonDocument d;
  if (deserializeJson(d, text) != DeserializationError::Ok || !d["engine"].is<int>()) return false;
  const int e = d["engine"].as<int>();
  if (e != 1 && e != 2) return false;
  engine = e;
  return true;
}

inline bool storeEngineFile(const std::string& dataDir, int engine) {
  if (engine != 1 && engine != 2) return false;
  fsutil::mkdirs(dataDir + "/mem");
  return fsutil::writeFileAtomic(engineFilePath(dataDir), std::string("{\"engine\":") + char('0' + engine) + "}\n");
}

inline EngineChoice engineChoice(const Config& cfg, const std::string& dataDir) {
  EngineChoice c;
  int e = 0;
  if (readEngineFile(dataDir, e)) {
    c.engine = e;
    c.from = "instance";
    return c;
  }
  const std::string env = cfg.get("NIMBUSD_ENGINE");
  if (env == "1" || env == "2") {
    c.engine = env == "2" ? 2 : 1;
    c.from = "env";
  }
  return c;
}

// ---- engine 2's counters (/api/state) --------------------------------------------------------
struct Engine2Stats {
  std::atomic<uint32_t> turns{0};
  std::atomic<uint64_t> sessIn{0}, sessOut{0};
  std::atomic<uint32_t> lastIn{0}, lastOut{0};
};

// ---- the outside-content mark ----------------------------------------------------------------
// The device's files::readsOthersFile: another person's file that `who` may read, or a downloaded one.
inline bool readsOthersFile(PosixFiles& files, const nimbus::orch::Principal& who, const std::string& path) {
  const nimbus::orch::StorePath sp = nimbus::orch::storePathFor(path);
  if (!sp.ok()) return false;
  std::lock_guard<std::recursive_mutex> g(files.mutex());
  return nimbus::orch::bringsOthersWords(files.toolsIndex(), sp.project, sp.name, who);
}

// A call as a rule of the turn must see it, as the engine's own viewOf: the tool it reaches, by its registry name, with that
// tool's arguments. (The device's tools mark the call in their own handlers, so it needs none.) A `more` call that reaches
// no tool (a listing, an unknown or refused name, arguments that cannot be read) has no name here: no tool ran, and the
// engine judges such a call itself, on the device too.
struct ReachedCall {
  std::string name, argsJson;
};
inline ReachedCall reachedCall(const nimbus::orch::ToolRegistry& reg, const std::string& name, const std::string& argsJson,
                               const nimbus::orch::Principal& who) {
  const std::string own = reg.resolveName(name);
  if (own.empty() || !reg.isRouter(own)) return {own.empty() ? name : own, argsJson};
  JsonDocument args;
  (void)deserializeJson(args, argsJson, DeserializationOption::NestingLimit(64));   // as the dispatch reads them
  ReachedCall r{nimbus::orch::moreTarget(reg, args.as<JsonObjectConst>(), who).name, "{}"};
  if (args["args"].is<JsonObjectConst>()) {
    r.argsJson.clear();
    serializeJson(args["args"], r.argsJson);
  }
  return r;
}

// run_code with a file that others wrote: what comes back, and what it stores, carries their words (lane E2-HAB1).
inline bool codeReadsOutside(PosixFiles& files, const std::string& argsJson, const nimbus::orch::Principal& who) {
  JsonDocument a;
  if (deserializeJson(a, argsJson) != DeserializationError::Ok) return true;   // what this cannot read, the tool may
  for (JsonVariantConst f : a["files"].as<JsonArrayConst>()) {
    const nimbus::orch::StorePath sp = nimbus::orch::storePathFor(f | "");
    if (sp.ok() && (nimbus::orch::othersFolder(sp.project) || readsOthersFile(files, who, sp.str()))) return true;
  }
  return false;
}

// Did this call read content the person did not write? web_search always (the device marks it even on
// its own refusal); a read_file or list_files under inbox/, chat/ or agents/, or a read of another person's file or a
// downloaded one, whatever became of it (lane E2-ASK1): a refused read can quote the file, a wrong `column` its first line.
// `name` and `argsJson` are the model's own: every way to name the tool gets one answer.
inline bool hostedReadsOutside(PosixFiles& files, const nimbus::orch::ToolRegistry& reg, const std::string& name,
                               const std::string& argsJson, const nimbus::orch::Principal& who) {
  const ReachedCall c = reachedCall(reg, name, argsJson, who);
  if (c.name == "web_search") return true;
  if (c.name == "run_code") return codeReadsOutside(files, c.argsJson, who);   // E2-HAB1
  // E2-SIGN1: a tool server's answer, refusals too, as on the device; not of an app in which only the owner writes (his tick).
  if (nimbus::orch::mcp::isNamespaced(c.name)) return !HostedApps::vouched(c.name);
  if (c.name != "read_file" && c.name != "list_files") return false;
  if (agent::plain::readsOutsidePath(c.name, c.argsJson)) return true;
  if (c.name != "read_file") return false;
  JsonDocument a;
  if (deserializeJson(a, c.argsJson) != DeserializationError::Ok || !a["path"].is<const char*>()) return false;
  return readsOthersFile(files, who, a["path"].as<std::string>());
}

// ---- search scope files ------------------------------------------------------------------------
inline bool hostedTextDoc(const std::string& name) {
  for (const char* ext : {".md", ".txt", ".json", ".csv", ".log"}) {
    const size_t n = std::strlen(ext);
    if (name.size() < n) continue;
    bool same = true;
    for (size_t i = 0; i < n && same; i++) same = std::tolower((unsigned char)name[name.size() - n + i]) == ext[i];
    if (same) return true;
  }
  return false;
}

// The words inside the person's stored files (nimbus/orch/file_search.h: one scan with the device), each hit as search
// shows it. Lane E2-Z9 (G95): `project` ("" = every project) narrows it to one project, as engine 1's files.search does.
inline bool hostedFileSearch(PosixFiles& files, const nimbus::orch::Principal& who, const std::string& query,
                             agent::plain::FileSearch& out, const std::string& project = std::string()) {
  constexpr uint32_t kWallMs = 20000;
  std::lock_guard<std::recursive_mutex> g(files.mutex());
  const uint32_t t0 = uint32_t(vclock::steadyMs());
  nimbus::orch::FileSearchIo io;
  io.read = [&files](const nimbus::orch::FileEntry& e, uint64_t at, size_t len, std::string& part) {
    return files.fetchAt(nimbus::orch::plainCopy(e.project), nimbus::orch::plainCopy(e.name), at, len, part);
  };
  io.goOn = [t0] { return uint32_t(vclock::steadyMs()) - t0 < kWallMs; };
  out = nimbus::orch::searchFiles(files.toolsIndex(), who, project, query, io);
  return true;
}

// ---- sub-agents: the brief's files and the whole report --------------------------------------
// A brief's file, text only, when `who` may read it ("" otherwise: the job notes it instead).
inline std::string hostedReadDoc(PosixFiles& files, const nimbus::orch::Principal& who, const std::string& project,
                                 const std::string& name) {
  std::lock_guard<std::recursive_mutex> g(files.mutex());
  nimbus::orch::FileStore& s = files.toolsIndex();
  const nimbus::orch::FileEntry* e = s.find(project, name);
  if (!e || !hostedTextDoc(name) || !s.readableBy(*e, who.ns, who.owner, who.owner || who.perms().readShared))
    return std::string();
  std::string body;
  return files.fetch(project, name, body) ? body : std::string();
}

inline bool hostedFileSize(agent::plain::HelperFile& f) {
  struct stat st {};
  if (::stat(f.path.c_str(), &st) != 0) return false;
  f.size = size_t(st.st_size);
  return true;
}
// Lane E2-SUB1: a file named for a helper, as `who` may read it (read_file's boundary): its size and its path on the disk.
inline bool hostedFindFile(PosixFiles& files, const nimbus::orch::Principal& who, agent::plain::HelperFile& f) {
  const size_t slash = f.name.find('/');
  if (slash == std::string::npos) return false;
  const std::string project = f.name.substr(0, slash), name = f.name.substr(slash + 1);
  std::lock_guard<std::recursive_mutex> g(files.mutex());
  nimbus::orch::FileStore& s = files.toolsIndex();
  const nimbus::orch::FileEntry* e = s.find(project, name);
  if (!e || !s.readableBy(*e, who.ns, who.owner, who.owner || who.perms().readShared)) return false;
  const std::string p = nimbus::orch::plainCopy(e->project), n = nimbus::orch::plainCopy(e->name);   // as stored: this disk tells letter case apart
  f.name = p + "/" + n;
  f.path = files.toolsPath(p, n);
  f.outside = e->outside || !s.ownedBy(*e, who.ns, false);   // readsOthersFile's rule
  return hostedFileSize(f);
}
// `want` bytes of it from `at`, all or none.
inline bool hostedReadFile(const agent::plain::HelperFile& f, size_t at, uint8_t* to, size_t want) {
  const int fd = ::open(f.path.c_str(), O_RDONLY);
  if (fd < 0) return false;
  size_t got = 0;
  while (got < want) {
    const ssize_t r = ::pread(fd, to + got, want - got, off_t(at + got));
    if (r < 0 && errno == EINTR) continue;
    if (r <= 0) break;
    got += size_t(r);
  }
  ::close(fd);
  return got == want;
}

// The JobEngine's persistResult on engine 2 (the device's jobFileDeps): a report of the agents project saved
// whole as agents/<id>-<name>.md; the outcome line the JobEngine appends ("" for any other project). `ns`:
// whose report it is (the spawning chat's namespace, "" = the owner's; lane E2-P-SUB2), as the device files it.
inline std::string persistAgentReport(PosixFiles& files, const std::string& project, const std::string& name,
                                      const std::string& tag, const std::string& text,
                                      const std::string& ns = std::string()) {
  std::string path, err;
  if (project != agent::plain::kAgentsProject || !agent::plain::agentReportPath(tag, name, path).ok())
    return std::string();
  // Lane E2-HST1 (item 104): whole, so its last line ends (a file without a line end reads as a write cut short).
  if (!files.put(project, path.substr(project.size() + 1), agent::plain::agentReportFile(text), err, ns))
    return "[persist FAILED: " + err + "]";
  return "[saved: " + path + "]";
}

// ---- the binding's owner lines in the instance's words ---------------------------------------
// The binding names the device's card; a hosted instance keeps the conversation on its disk. Chosen by the line's
// kind (plain::OwnerLine), never by its text: several kinds share their words since the owner's copy pass (E2-COPYA).
inline std::string hostedOwnerLine(agent::plain::OwnerLine k) {
  using K = agent::plain::OwnerLine;
  if (k == K::NotLoaded)
    return "The stored conversation could not be loaded; what you say now is kept in memory only until the "
           "instance's disk answers again.";
  if (k == K::ImportStuck)
    return "The earlier conversation could not be imported, so what you say now is kept in memory only. Send /clear "
           "to keep it in a new conversation; the earlier one stays stored on this instance.";
  if (k == K::HeldWaiting)
    return "This chat cannot start yet: another conversation is kept in memory because the instance's disk is not "
           "storing it now. It is stored by itself when the disk answers again. Send the message again later.";
  const char* own = agent::plain::ownerLineText(k);
  return own ? nimbus::orch::placed(own) : std::string();   // lane E2-FIX650 (52)
}

}  // namespace nimbusd

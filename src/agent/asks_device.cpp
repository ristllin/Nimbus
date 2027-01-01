// asks_device.cpp - the device's desk of what waits for the owner (asks_device.h, lane E2-ASK2).
#include "asks_device.h"

#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE != 2
#error "asks_device.cpp is engine 2's: build it only in an env with -DNIMBUS_ENGINE=2"
#endif

#include <Arduino.h>
#include <ArduinoJson.h>
#include <esp_random.h>
#include <time.h>

#include <atomic>

#include "../sys/agent_log.h"
#include "app_log_store.h"
#include "connectors.h"
#include "device_notice.h"
#include "files_subsystem.h"
#include "fs_atomic.h"
#include "loops_subsystem.h"
#include "memory_subsystem.h"
#include "nimbus/harness/plain/ask_words.h"
#include "nimbus/harness/plain/chat_commands.h"   // routineHidden
#include "nimbus/harness/plain/kept_calls.h"
#include "nimbus/harness/plain/notices.h"         // askRowTag
#include "nimbus/harness/turn_memory.h"           // PsramFirstScope
#include "nimbus/orch/file_aids.h"                // join, Num
#include "nimbus/orch/mcp_client.h"
#include "notes_device.h"
#include "orchestrator.h"
#include "orchestrator_common.h"
#include "schedule_device.h"
#include "skills.h"
#include "telegram.h"
#include "tools_plain_connectors.h"

namespace agent::asksdev {

namespace {

namespace orch = nimbus::orch;
using orch::aids::detail::join;
using orch::aids::detail::Num;
using plain::AskEntry;
using plain::AskKind;
using plain::AskThing;
using plain::KeptCall;

constexpr char kDeskPath[] = "/data/asks.txt";
std::atomic<bool> s_dirty{true};   // the first pass reads everything

orch::Principal owner() { return orch::principalForRole("owner", orch::Role::Admin); }
uint64_t epoch() {
  const time_t now = time(nullptr);
  return now < 1600000000 ? 0 : (uint64_t)now;
}
std::string hm(uint64_t at) {
  if (!at) return std::string();
  const time_t t = (time_t)at;
  struct tm l;
  localtime_r(&t, &l);
  char out[8];
  snprintf(out, sizeof out, "%02d:%02d", l.tm_hour, l.tm_min);
  return out;
}

// ---- the calls that wait ------------------------------------------------------------------------
struct CallHost : plain::KeptHost {
  static std::string path(size_t slot) { return join({"/data/call", Num(slot), ".txt"}); }
  bool write(size_t slot, const std::string& blob) override { return writeFileAtomic(path(slot).c_str(), blob, "kept call"); }
  bool read(size_t slot, std::string& blob) override { return readSmallFile(path(slot).c_str(), blob, 16384); }
  uint32_t random() override { return esp_random(); }
  uint64_t now() override { return epoch(); }
  std::string listSum(const std::string& tool) override {
    const std::string server = orch::mcp::serverOf(tool);
    return server.empty() ? std::string() : applog::listSum(server.c_str());
  }
  // The access rules are the registry's own, at the call. Here: is the app there, with a tool list to compare?
  std::string closed(const KeptCall& k, const std::string&) override {
    const std::string server = orch::mcp::serverOf(k.tool);
    for (int i = 0; i < 4 && !server.empty() && !memory::registry().has(k.tool); ++i) connectors::mcp::sync(memory::registry());
    return memory::registry().has(k.tool) ? std::string() : std::string("it can't be reached just now");
  }
  plain::KeptRun run(const KeptCall& k, const std::string& args) override { return orchestrator::runKept(k.chat, k.tool, args); }
};
CallHost s_callHost;
plain::KeptCalls* s_calls = nullptr;
std::vector<std::string> s_cut;   // what the last restart cut: told once he can be

plain::KeptCalls& calls() {
  if (!s_calls) {
    s_calls = new plain::KeptCalls(s_callHost);
    s_cut = s_calls->load();
  }
  return *s_calls;
}

// ---- the stores -----------------------------------------------------------------------------------
void waitingNotes(std::vector<AskThing>& out, uint32_t& unread) {
  memory::Lock lk;   // the notes' files: one writer at a time
  bool read = plain::noteAsks(notesdev::notebook(), owner(), "", "", out);
  for (const orch::Tenant& t : orchestrator::tenantSnapshot())
    if (t.role != orch::Role::Admin) read &= plain::noteAsks(notesdev::notebook(), orch::principalForRole(t.chatId, orch::Role::User), t.chatId, t.label, out);
  if (!read) unread |= 1u << unsigned(AskKind::Note);
}

bool routineWaits(const orch::LoopRecord& l) {
  return l.createdBy == orch::CreatedBy::Agent && !l.approved && !plain::routineHidden(l.id) && !loops::isReservedId(String(l.id.c_str()));
}

// What became of a call, for its conversation: one line of the device's. The app's own answer goes into a file whose reading counts
// as outside content.
void noteOutcome(const AskEntry& e, const std::string& answer) {
  const KeptCall* k = calls().find(e.id);
  if (!k) return;
  std::string file, err;
  if (!answer.empty() && !orch::mcp::serverOf(k->tool).empty()) {
    const std::string name = join({"app-", Num(e.n), ".txt"});
    const bool his = orchestrator::samePerson(k->chat, notice::ownerChat().c_str());
    if (files::saveBytes("inbox", name, reinterpret_cast<const uint8_t*>(answer.data()), answer.size(), err, his ? std::string() : k->chat))
      file = "inbox/" + name;
    else
      files::noteRefusal(err);   // a full store is noted, as every save path does
  }
  const std::string line = plain::keptOutcome(*k, e.n, hm(epoch()), answer, file);
  notice::record(String(k->chat.c_str()), String(line.c_str()), "", /*outside=*/false);
}

bool carryRoutine(const std::string& id, bool yes, std::string& line) {
  const String s(id.c_str());
  const bool done = yes ? loops::approveLoop(s) : loops::cancelLoop(s);
  if (done && !yes) scheduledev::forget(id);
  line = !done ? "That routine isn't there any more." : yes ? "Done. The routine is approved and runs on its schedule." : "Done. The routine is deleted.";
  return done;
}
bool carryDownload(const std::string& id, bool yes, std::string& line) {
  const uint32_t n = (uint32_t)strtoul(id.c_str(), nullptr, 10);
  const bool done = yes ? files::fetchApprove(n) : files::fetchDeny(n);
  line = !done ? "That download isn't waiting any more."
               : yes ? "Approved. Downloading now; you'll get a message when it's done." : "Declined. It won't be downloaded.";
  return done;
}

struct DeskHost : plain::AskHost {
  void waiting(std::vector<AskThing>& out, uint32_t& unread) override {
    {
      memory::Lock lk;
      if (!skills::sdAvailable()) unread |= 1u << unsigned(AskKind::Skill);
      else plain::skillAsks(skills::store(), out);
    }
    loops::withTable([&out](std::vector<orch::LoopRecord>& all) {
      for (const orch::LoopRecord& l : all)
        if (routineWaits(l)) out.push_back(plain::routineAsk(l));
    });
    waitingNotes(out, unread);
    for (const connectors::mcp::WaitingServer& s : connectors::mcp::waitingServers()) out.push_back(plain::serverAsk(s.name, s.url, s.rest, s.tools));
    for (const orch::FetchReq& r : files::fetchWaiting()) out.push_back(plain::downloadAsk(r));
    calls().waiting(out);
  }
  bool carry(const AskEntry& e, bool yes, std::string& line) override {
    switch (e.kind) {
      case AskKind::Skill: {
        memory::Lock lk;
        return plain::carrySkill(skills::store(), e.id, yes, line);
      }
      case AskKind::Routine: return carryRoutine(e.id, yes, line);
      case AskKind::Note: {
        memory::Lock lk;
        return plain::carryNote(notesdev::notebook(), owner(), e.id, yes, line);
      }
      case AskKind::Server: return connectors::mcp::answerServer(e.id, yes, line);
      case AskKind::Download: return carryDownload(e.id, yes, line);
      case AskKind::Call: {
        std::string answer;
        const bool done = calls().carry(e.id, yes, line, answer);
        if (done) noteOutcome(e, answer);
        return done;
      }
    }
    return false;
  }
  std::string show(const AskEntry& e) override {
    std::string out;
    if (e.kind == AskKind::Call) return calls().show(e.id);
    if (e.kind == AskKind::Skill) {
      memory::Lock lk;
      return plain::skillAskText(skills::store(), e.id);
    }
    loops::withTable([&](std::vector<orch::LoopRecord>& all) {
      for (const orch::LoopRecord& l : all)
        if (e.kind == AskKind::Routine && l.id == e.id) out = plain::routineAskText(l);
    });
    return out;
  }
  bool save(const std::string& file) override { return writeFileAtomic(kDeskPath, file, "asks"); }
  uint32_t random() override { return esp_random(); }
  uint64_t now() override { return epoch(); }
  std::string clock(uint64_t at) override { return hm(at); }
};
DeskHost s_deskHost;
plain::AskDesk* s_desk = nullptr;
plain::TapCrowd s_crowd;

// The one desk, read from its file at the first use. Null while the file area is not there: nothing is numbered then.
plain::AskDesk* desk() {
  if (!s_desk && flashMounted()) {
    s_desk = new plain::AskDesk(s_deskHost);
    std::string file;
    const bool there = readSmallFile(kDeskPath, file, 32768);
    s_desk->load(file, there);
  }
  return s_desk;
}

// To the owner's Telegram chat, with buttons; the card of an action he asked for on the web page stands there too, as does every
// card when he has no Telegram chat. The conversation keeps the card's number alone.
bool sendCard(const plain::AskCard& c, AskKind kind) {
  const String to = notice::ownerChat(), text(c.text.c_str());
  const String tag(plain::askRowTag(c.n, unsigned(kind)).c_str());
  const bool web = !to.length() || c.chat == "web";
  // notice-route: recorded below, with the card's own tag
  if (to.length() && !telegram::sendAsIs(to, text, c.buttons)) return false;   // the reply queue is full: the next pass
  if (to.length()) notice::record(to, text, tag.c_str());
  if (web) notice::record("web", text, tag.c_str());
  return true;
}

struct DeviceTaps : plain::TapIo {
  bool owner(const std::string& chat) override { return telegram::isOwner(String(chat.c_str())); }
  void answer(const std::string& id, const std::string& toast) override { telegram::answerTap(id, toast); }
  bool edit(const std::string& chat, int64_t m, const std::string& text) override { return telegram::editText(chat, m, text); }
  void strip(const std::string& chat, int64_t m) override { telegram::dropButtons(chat, m); }
  // notice-route: what he asked to see; the conversation does not keep it
  void send(const std::string& chat, const std::string& text, const nimbus::net::TgButtons& b) override {
    (void)telegram::sendAsIs(String(chat.c_str()), String(text.c_str()), b);
  }
};

AskKind kindOf(uint32_t n) {
  for (const AskEntry& e : s_desk->entries())
    if (e.n == n) return e.kind;
  return AskKind::Skill;
}

__attribute__((noinline)) void tellCut() {
  (void)calls();
  while (!s_cut.empty()) {
    const std::string line = join({"The device restarted while \"", plain::askLine(s_cut.back(), 120),
                                   "\" was running. It may have gone through: check before you repeat it."});
    if (!notice::toOwner(String(line.c_str()), nullptr)) return;
    s_cut.pop_back();
  }
}

// The words of what this turn read, where the entry with `id` stands.
std::string entryShown(const plain::TurnCtx& t, const std::string& id) {
  if (!t.shown) return std::string();
  orch::tx::Item it;
  for (size_t i = t.shown->count(); i-- > 0;) {
    orch::tx::ArenaEntry e;
    if (!t.shown->header(i, e).ok() || e.turn != t.turn || e.kind != orch::tx::ItemKind::Result || !t.shown->get(i, it).ok()) continue;
    const std::string found = plain::entryWith(it.x, id);
    if (!found.empty()) return found;
  }
  return std::string();
}

bool keeps(const std::string& tool) {
  return !orch::mcp::serverOf(tool).empty() || tool == "send" || tool == "share_file" || tool == "agent_start" || tool == "schedule";
}

}  // namespace

void dirty() { s_dirty.store(true, std::memory_order_relaxed); }

void look() {
  const PsramFirstScope psram;
  if (plain::AskDesk* d = desk()) d->scan();
}

uint32_t number(AskKind kind, const std::string& id) {
  plain::AskDesk* d = desk();
  return d ? d->listed(kind, id) : 0;
}

__attribute__((noinline)) void pump() {
  plain::AskDesk* d = desk();
  if (!d) return;
  const PsramFirstScope psram;
  tellCut();
  if (s_dirty.exchange(false, std::memory_order_relaxed)) d->scan();
  plain::AskCard c;
  if (!d->next(c)) return;
  if (orchestrator::heldForQuiet(c.chat)) return;
  if (sendCard(c, kindOf(c.n))) d->told(c.n);
}

__attribute__((noinline)) void onTap(const nimbus::tg::Tap& t) {
  plain::AskDesk* d = desk();
  const PsramFirstScope psram;
  DeviceTaps io;
  if (d) plain::serveTap(*d, t, io, s_crowd, millis() / 1000);
  else if (s_crowd.mayAnswer(millis() / 1000)) io.answer(t.id, "");   // no file area: nothing waits
  dirty();
}

bool command(const orch::Command& c, std::string& reply) {
  plain::AskDesk* d = desk();
  const PsramFirstScope psram;
  if (!d || !plain::askCommand(*d, c, reply)) return false;
  dirty();
  return true;
}

std::string serverLines() {
  look();
  std::string out;
  for (const connectors::mcp::WaitingServer& s : connectors::mcp::waitingServers()) {
    const uint32_t n = number(AskKind::Server, s.name);
    const Num num(n);
    out += join({"\"", plain::askLine(s.name, 60), s.tools.empty() ? "\" waits for your OK" : "\" has other tools than when you approved it"});
    if (n) out += join({": send /mcp approve ", num, " or /mcp deny ", num});
    out += ".\n";
  }
  return out;
}

plain::Status keep(const plain::TurnCtx& t, const plain::ToolCall& c) {
  const auto no = [](const char* where) { return plain::Status::fail(orch::tx::Err::InvalidArgument, where); };
  if (!keeps(c.name) || !plain::personTrigger(t.trigger)) return no("e2.rails.other");   // nobody writes in this turn: nothing of an app waits
  const PsramFirstScope psram;
  std::string id;
  const std::string about = !orch::mcp::serverOf(c.name).empty() && plain::onlyIds(c.argsJson, id) ? entryShown(t, id) : std::string();
  const plain::KeptCalls::Keep k = calls().keep(t, c, about);
  dirty();
  using K = plain::KeptCalls::Keep;
  return k == K::Kept || k == K::Same ? plain::Status::success() : no(k == K::Full ? "e2.rails.full" : "e2.rails.kept");
}

plain::AppTool appTool(const std::string& tool) {
  const std::string server = orch::mcp::serverOf(tool);
  const std::string name = tool.substr(std::min(tool.size(), server.size() + 5));
  plain::AppTool out;
  const bool changed = applog::listChanged(server.c_str());
  out.reads = applog::mark(server.c_str(), name.c_str()) == 'r';
  const bool dropped = calls().droppedLately();
  orch::ConnectorInfo c;
  if (!changed && !dropped && connectors::mcp::serverEntry(server, c))
    for (const std::string& t : c.freeTools) out.free |= t == name;
  out.asks = changed || dropped || calls().pressed(tool);
  return out;
}

bool droppedLately() { return calls().droppedLately(); }

bool vouched(const std::string& tool) {
  if (tool.empty()) return !applog::anyChanged();
  const std::string server = orch::mcp::serverOf(tool);
  orch::ConnectorInfo c;
  return connectors::mcp::serverEntry(server, c) && c.ownOnly && !applog::listChanged(server.c_str());
}

}  // namespace agent::asksdev

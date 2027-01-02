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
#include "nimbus/orch/mcp_client.h"
#include "notes_device.h"
#include "orchestrator.h"
#include "orchestrator_common.h"
#include "schedule_device.h"
#include "skills.h"
#include "store.h"
#include "telegram.h"
#include "tools_plain_connectors.h"

namespace agent::asksdev {

namespace {

namespace orch = nimbus::orch;
using plain::askSay;
using plain::AskEntry;
using plain::AskKind;
using plain::AskThing;
using plain::KeptCall;

constexpr char kDeskPath[] = "/data/asks.txt", kNumbersPath[] = "/data/asks-n.txt";
std::atomic<bool> s_dirty{true};   // the first pass reads everything
std::atomic<unsigned> s_open{0};   // ... and counts what is open

orch::Principal owner() { return orch::principalForRole("owner", orch::Role::Admin); }
uint64_t epoch() {
  const time_t now = time(nullptr);
  return now < 1600000000 ? 0 : (uint64_t)now;
}
std::string timeText(uint64_t at, const char* form) {
  char out[24] = "";
  const time_t t = (time_t)at;
  struct tm l;
  if (at && localtime_r(&t, &l)) strftime(out, sizeof out, form, &l);
  return out[0] == ' ' ? out + 1 : out;
}
std::string hm(uint64_t at) { return timeText(at, "%H:%M"); }
std::string day(uint64_t at) { return timeText(at, "%e %b %H:%M"); }   // "2 Jan 14:02": a file's time

// Whose chat it is, for a card: "Kim (777)"; "" the owner's own.
std::string personOf(const std::string& chat) {
  std::string label;
  if (chat.empty() || orchestrator::samePerson(chat, notice::ownerChat().c_str())) return label;
  for (const orch::Tenant& t : orchestrator::tenantSnapshot())
    if (t.chatId == chat) label = t.label;
  return plain::keptPerson(label, chat);
}

// The routines that wait, as cards in `waits`; or, without it, the text of the one with this id.
std::string routines(std::vector<AskThing>* waits, const char* id) {
  std::string out;
  loops::withTable([&](std::vector<orch::LoopRecord>& all) {
    for (const orch::LoopRecord& l : all) {
      if (!waits && l.id == id) out = plain::routineAskText(l, personOf(l.chatId));
      if (waits && l.createdBy == orch::CreatedBy::Agent && !l.approved && !plain::routineHidden(l.id) && !loops::isReservedId(String(l.id.c_str())))
        plain::routineAsk(l, personOf(l.chatId), *waits);
    }
  });
  return out;
}

// ---- the calls that wait ------------------------------------------------------------------------
struct CallHost : plain::KeptHost {
  static std::string path(size_t slot) { return askSay("/data/call%u.txt", unsigned(slot)); }
  bool write(size_t slot, const std::string& blob) override { return writeFileAtomic(path(slot).c_str(), blob, "kept call"); }
  bool read(size_t slot, std::string& blob) override { return readSmallFile(path(slot).c_str(), blob, 16384); }
  uint32_t random() override { return esp_random(); }
  uint64_t now() override { return epoch(); }
  std::string listSum(const std::string& tool) override {
    const std::string server = orch::mcp::serverOf(tool);
    return server.empty() ? std::string() : applog::listSum(server.c_str());
  }
  std::string otherList(const std::string& tool) override { return applog::otherList(orch::mcp::serverOf(tool).c_str()); }
  void said(const plain::TurnCtx& t, const std::string& server, plain::KeptIds& ids) override { plain::readAnswers(t, server, ids); }
  plain::KeptFact fact(const std::string& tool, const std::string& args) override {
    if (tool != "schedule") return plain::keptFiles(args, files::toolsIo(), day);
    plain::KeptFact out;
    const std::string now = routines(nullptr, plain::keptArg(args, "id").c_str());
    if (!now.empty()) out.shown = askSay("It is now: %s\n", plain::keptValue(now).c_str());
    return out;
  }
  std::string who(const std::string& chat) override { return personOf(chat); }
  // The access rules are the registry's own, at the call. Here: is the app there, with a tool list to compare?
  std::string closed(const KeptCall& k, const std::string&) override {
    if (!memory::registry().has(k.tool)) (void)connectors::mcp::reach(memory::registry(), k.tool, /*pressed=*/true);
    return memory::registry().has(k.tool) ? std::string() : std::string("it can't be reached just now");
  }
  plain::KeptRun run(const KeptCall& k, const std::string& args) override {
    std::vector<AskThing> before, after;
    if (k.tool == "schedule") (void)routines(&before, "");
    plain::KeptRun r = orchestrator::runKept(k.chat, k.tool, args);
    if (k.tool == "schedule" && r.ok) (void)routines(&after, "");   // his tap was the yes to the routine itself: no second question
    for (const AskThing& t : after) {
      bool was = false;
      for (const AskThing& b : before) was |= b.id == t.id;
      if (!was || t.id == plain::keptArg(args, "id")) loops::approveLoop(String(t.id.c_str()));
    }
    return r;
  }
};
CallHost s_callHost;
plain::KeptCalls* s_calls = nullptr;
std::vector<KeptCall> s_cut;   // what the last restart cut: told once he can be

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

// What became of a call, for its conversation: one line of the device's. The app's own answer goes into a file whose reading counts
// as outside content.
void noteOutcome(const AskEntry& e, const std::string& answer) {
  const KeptCall* k = calls().find(e.id);
  if (!k) return;
  std::string file, err;
  if (!answer.empty() && !orch::mcp::serverOf(k->tool).empty()) {
    const std::string name = askSay("app-%u.txt", unsigned(e.n));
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
    (void)routines(&out, "");
    waitingNotes(out, unread);
    connectors::mcp::waitingServers(out);
    files::fetchWaiting(out);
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
    if (e.kind == AskKind::Call) return calls().show(e.id);
    if (e.kind != AskKind::Skill) return routines(nullptr, e.kind == AskKind::Routine ? e.id.c_str() : "");
    memory::Lock lk;
    return plain::skillAskText(skills::store(), e.id);
  }
  bool mayHaveRun(const AskEntry& e) override { return calls().mayHaveRun(e.id); }
  bool save(const std::string& file) override { return writeFileAtomic(kDeskPath, file, "asks"); }
  uint32_t reserved() override { return (uint32_t)strtoul(readSmallFile(kNumbersPath).c_str(), nullptr, 10); }
  bool reserve(uint32_t n) override { return writeFileAtomic(kNumbersPath, askSay("%u", unsigned(n)), "asks"); }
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

// The card on its way: in the reply queue until Telegram has each part of it, or a part was given up (cardOut).
struct Out {
  uint32_t n = 0, again = 0;   // again: millis() of the next try after a failure
  uint8_t misses = 0;
  bool lost = false, through = false;
} s_out;
constexpr uint8_t kTries = 5;
constexpr uint32_t kAgainMs = 60000;

// What the reply queue said of it since. False: a card is on its way still, or waits for its next try.
bool outcome(plain::AskDesk& d) {
  if (s_out.n && s_out.through) {
    s_out.misses = s_out.lost ? s_out.misses + 1 : 0;
    // After kTries the web page has it all the same: /ok and /no answer it there. Not all of it reached him, and the desk knows that.
    if (!s_out.misses || s_out.misses >= kTries) d.told(s_out.n, !s_out.lost), s_out.misses = 0;
    else s_out.again = millis() + kAgainMs;
    s_out.n = 0;
  }
  return !s_out.n && (!s_out.misses || (int32_t)(millis() - s_out.again) >= 0);
}

// To the owner's Telegram chat, with buttons; the card of an action he asked for on the web page stands there too, as does every
// card when he has no Telegram chat. The conversation keeps the card's number alone.
bool sendCard(const plain::AskCard& c) {
  const String to = notice::ownerChat(), text(c.text.c_str());
  const String tag(plain::askRowTag(c.n, unsigned(c.kind)).c_str());
  const bool web = !to.length() || c.chat == "web";
  // notice-route: recorded below, with the card's own tag
  if (to.length() && !telegram::sendAsIs(to, text, c.buttons)) return false;   // the reply queue is full: the next pass
  if (s_out.misses) return true;   // once more: the conversation has it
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
  bool send(const std::string& chat, const std::string& text) override { return telegram::sendAsIs(String(chat.c_str()), String(text.c_str()), {}); }
};

__attribute__((noinline)) void tellCut() {
  (void)calls();
  while (!s_cut.empty()) {
    const std::string line = askSay("The device restarted while \"%s\" was running. It may have gone through: check before you repeat it.",
                                    plain::askLine(plain::keptTitle(s_cut.back().tool), 120).c_str());
    if (!notice::toOwner(String(line.c_str()), nullptr)) return;
    s_cut.pop_back();
  }
}

bool keeps(const std::string& tool) {
  return !orch::mcp::serverOf(tool).empty() || tool == "send" || tool == "share_file" || tool == "agent_start" || tool == "schedule";
}

}  // namespace

void dirty() { s_dirty.store(true, std::memory_order_relaxed); }
unsigned waiting() { return s_open.load(std::memory_order_relaxed); }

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
  if (s_dirty.exchange(false, std::memory_order_relaxed)) {
    d->scan();
    unsigned open = 0;
    for (const plain::AskEntry& e : d->entries()) open += e.state == plain::AskState::Open;
    s_open.store(open, std::memory_order_relaxed);
  }
  plain::AskCard c;
  if (!outcome(*d) || !d->next(c)) return;
  if (!c.asked && orchestrator::heldForQuiet(c.chat)) return;   // one he asked for just now is no notice
  if (!sendCard(c)) return;
  if (!notice::ownerChat().length()) return d->told(c.n);
  s_out.n = c.n, s_out.lost = s_out.through = false;
}

void cardOut(uint32_t n, bool out, bool last) {
  if (n != s_out.n) return;
  s_out.lost |= !out;
  s_out.through |= last;
}

__attribute__((noinline)) void onTap(const nimbus::tg::Tap& t) {
  plain::AskDesk* d = desk();
  const PsramFirstScope psram;
  DeviceTaps io;
  if (d) (void)outcome(*d);
  if (d) plain::serveTap(*d, t, io, s_crowd, millis() / 1000);
  else if (s_crowd.mayAnswer(millis() / 1000)) io.answer(t.id, "");   // no file area: nothing waits
  dirty();
}

bool command(const orch::Command& c, const std::string& chat, std::string& reply) {
  plain::AskDesk* d = desk();
  const PsramFirstScope psram;
  if (d) (void)outcome(*d);
  const bool telegram = !chat.empty() && (chat[0] == '-' || isdigit((unsigned char)chat[0]));   // else the page, the cable, his voice
  const bool here = !telegram || chat == notice::ownerChat().c_str();
  if (!d || !plain::askCommand(*d, c, /*group=*/telegram && chat[0] == '-', reply, here)) return false;
  dirty();
  return true;
}

std::string serverLines() {
  look();
  std::string out;
  std::vector<AskThing> waits;
  connectors::mcp::waitingServers(waits);
  for (const AskThing& t : waits) {
    const unsigned n = number(AskKind::Server, t.id);
    plain::askAdd(out, n ? "%s To answer, send /mcp approve %u or /mcp deny %u.\n" : "%s\n", t.text.c_str(), n, n);
  }
  return out;
}

plain::Status keep(const plain::TurnCtx& t, const plain::ToolCall& c) {
  const auto no = [](const char* where) { return plain::Status::fail(orch::tx::Err::InvalidArgument, where); };
  if (!keeps(c.name) || !plain::personTrigger(t.trigger)) return no("e2.rails.other");   // nobody writes in this turn: nothing of an app waits
  const PsramFirstScope psram;
  const plain::KeptCalls::Keep k = calls().keep(t, c);
  dirty();
  using K = plain::KeptCalls::Keep;
  return k == K::Kept || k == K::Same ? plain::Status::success() : no(k == K::Full ? "e2.rails.full" : "e2.rails.kept");
}

// The rails ask about a tool that is not registered: only its app's list can say more (after a restart it may not be read yet).
__attribute__((noinline)) static plain::AppTool notHere(const std::string& tool) {
  plain::AppTool out;
  out.away = connectors::mcp::reach(memory::registry(), tool);
  return out;
}

plain::AppTool appTool(const std::string& tool) {
  if (memory::registry().resolveName(tool).empty()) return notHere(tool);
  const std::string server = orch::mcp::serverOf(tool);
  const std::string name = tool.substr(std::min(tool.size(), server.size() + 5));
  plain::AppTool out;
  const bool changed = applog::listChanged(server.c_str());
  out.reads = applog::mark(server.c_str(), name.c_str()) == 'r';
  const bool dropped = calls().droppedLately();
  out.asks = changed || dropped || calls().pressed(tool);
  out.free = !changed && !dropped && connectors::mcp::ownerLets(server, name);
  return out;
}

bool droppedLately() { return calls().droppedLately(); }

bool vouched(const std::string& tool) {
  if (tool.empty()) return !applog::anyChanged();
  const std::string server = orch::mcp::serverOf(tool);
  return !applog::listChanged(server.c_str()) && connectors::mcp::ownerLets(server, "");
}

}  // namespace agent::asksdev

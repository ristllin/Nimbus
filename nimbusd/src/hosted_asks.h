#pragma once
#include <algorithm>
#include <functional>
#include <random>
#include <string>
#include <vector>

#include "engine2_host.h"
#include "hosted_apps.h"   // his tool servers (lane E2-SIGN1)
#include "hosted_loops.h"
#include "hosted_notes.h"
#include "hosted_settings.h"   // localTime
#include "hosted_skills.h"
#include "nimbus/harness/plain/ask_words.h"
#include "nimbus/harness/plain/chat_commands.h"
#include "nimbus/harness/plain/kept_calls.h"
#include "posix_fs.h"

// hosted_asks - the instance's desk of everything that waits for the owner (lane E2-ASK2): one table (plain/asks.h) over the
// skills, the routines, the notes and the calls that were written after text from outside. The role src/agent/asks_device.cpp
// plays on a device: a card goes to his Telegram chat with buttons, and to the web chat; he answers it with a tap, or with /ok 3
// and /no 3. Engine thread only. Files: <data>/asks.txt, <data>/call<slot>.txt.
namespace nimbusd {

// How a card and the answer to a tap go out on Telegram. All null: no bot, so the cards stand in the web chat alone.
struct AskTelegram {
  std::function<bool(const std::string& chat, const std::string& text, const nimbus::net::TgButtons& buttons)> send;
  std::function<void(const std::string& queryId, const std::string& toast)> answer;
  std::function<bool(const std::string& chat, int64_t messageId, const std::string& text)> edit;
  std::function<void(const std::string& chat, int64_t messageId)> strip;
};

struct HostedAskParts {
  std::string dataDir, webChat;
  HostedSkills* skills = nullptr;
  HostedLoops* loops = nullptr;
  Engine2Host* host = nullptr;
  HostedApps* apps = nullptr;
  // What an app answered to a kept call, as a file from outside. False: the store did not take it.
  std::function<bool(const std::string& name, const std::string& bytes, const std::string& chat)> keepAnswer;
  std::function<std::string()> ownerChat;                    // his Telegram chat ("": none)
  std::function<bool(const std::string& chat)> owner;        // the owner rule
  std::function<std::string(const std::string& chat)> who;   // a chat's person for a card ("": he himself)
  std::function<std::vector<agent::plain::HeldMember>()> members;
  std::function<void(const std::string& chat, const std::string& text)> deliver;
  AskTelegram telegram;
};

class HostedAsks : private agent::plain::AskHost, private agent::plain::KeptHost {
  using AskKind = agent::plain::AskKind;
  using AskEntry = agent::plain::AskEntry;
  using AskThing = agent::plain::AskThing;
  using KeptCall = agent::plain::KeptCall;

 public:
  explicit HostedAsks(HostedAskParts p) : p_(std::move(p)), calls_(*this), desk_(*this) {
    cut_ = calls_.load();
    std::string file;
    const bool there = fsutil::readFile(deskPath(), file);
    desk_.load(file, there);
    desk_.scan(p_.webChat);   // before the first turn: what waited under an earlier version is not asked about again, the first new one is
  }

  void dirty() { dirty_ = true; }
  uint32_t number(AskKind kind, const std::string& id) { return desk_.listed(kind, id); }
  void look() { desk_.scan(); }
  // How many things wait for his yes or no, as the last scan found them.
  unsigned open() const {
    unsigned n = 0;
    for (const AskEntry& e : desk_.entries()) n += e.state == agent::plain::AskState::Open;
    return n;
  }

  // Between turns: what changed is read, and at most one card goes out. True when one did.
  bool pump() {
    tellCut();
    const uint64_t at = vclock::epoch();
    if (dirty_ || at - lookedAt_ >= 30) {   // what he answered on the page shows here by itself
      dirty_ = false;
      lookedAt_ = at;
      desk_.scan(p_.webChat);
    }
    agent::plain::AskCard c;
    if (at - triedAt_ < kAgainS || !desk_.next(c)) return false;
    if (!c.asked && p_.host->cardWaits(c.chat)) return false;   // one he asked for just now is no notice
    const std::string to = telegramChat();
    const bool out = to.empty() || p_.telegram.send(to, c.text, c.buttons);
    if (!out && ++misses_ < kTries) {
      triedAt_ = at;
      return false;
    }
    misses_ = 0;   // after kTries refusals the page's chat has it all the same: /ok and /no answer it there
    if (p_.deliver) p_.deliver(p_.webChat, c.text);
    desk_.told(c.n, out);
    p_.host->keepLine(p_.webChat, c.text, agent::plain::askRowTag(c.n, unsigned(kindOf(c.n))));
    return true;
  }

  void onTap(const nimbus::tg::Tap& t) {
    Taps io(p_);
    agent::plain::serveTap(desk_, t, io, crowd_, vclock::epoch());
    dirty_ = true;
  }

  // The typed answers and the lists with their numbers: /ok, /no, /skill, /loops, /loop. `chat`: the page, or any Admin's. A card
  // goes to the first Admin's chat and to the page: who types it there asks for it. False: none of these.
  bool command(const nimbus::orch::Command& c, const std::string& chat, std::string& reply) {
    const bool here = chat == p_.webChat || chat == telegramChat();
    if (agent::plain::askCommand(desk_, c, /*group=*/chat[0] == '-', reply, here)) return dirty_ = true;
    if (c.verb == "skill" && p_.skills) {
      desk_.scan(p_.webChat);
      reply = agent::plain::skillCommand(p_.skills->store(), c.args, /*selfApprove=*/false, nullptr,
                                         [this](const std::string& id) { return number(AskKind::Skill, id); });
      return true;
    }
    if (c.verb == "loops" || (c.verb == "loop" && c.args.empty())) {
      desk_.scan(p_.webChat);
      reply = routineList();
      return true;
    }
    return false;
  }

  // RailsDeps::pending for the calls no store of their own keeps.
  agent::plain::Status keep(const agent::plain::TurnCtx& t, const agent::plain::ToolCall& c) {
    namespace tx = nimbus::orch::tx;
    dirty_ = true;
    const bool app = p_.apps && !nimbus::orch::mcp::serverOf(c.name).empty();
    const bool ours = app || c.name == "send" || c.name == "share_file" || c.name == "agent_start" || c.name == "schedule";
    if (!ours || !agent::plain::personTrigger(t.trigger)) return agent::plain::Status::fail(tx::Err::InvalidArgument, "e2.rails.other");
    using K = agent::plain::KeptCalls::Keep;
    const K k = calls_.keep(t, c);
    if (k == K::Full) return agent::plain::Status::fail(tx::Err::InvalidArgument, "e2.rails.full");
    return k == K::Kept || k == K::Same ? agent::plain::Status::success() : agent::plain::Status::fail(tx::Err::InvalidArgument, "e2.rails.kept");
  }
  bool droppedLately() { return calls_.droppedLately(); }
  // RailsDeps::app and marked.
  agent::plain::AppTool app(const std::string& tool) {
    return p_.apps ? p_.apps->tool(tool, calls_.droppedLately(), calls_.pressed(tool)) : agent::plain::AppTool{};
  }
  bool listsMarked() const { return p_.apps && p_.apps->listsMarked(); }

 private:
  struct Taps : agent::plain::TapIo {
    explicit Taps(const HostedAskParts& parts) : p(parts) {}
    const HostedAskParts& p;
    bool owner(const std::string& chat) override { return p.owner && p.owner(chat); }
    void answer(const std::string& id, const std::string& toast) override { if (p.telegram.answer && !id.empty()) p.telegram.answer(id, toast); }
    bool edit(const std::string& chat, int64_t id, const std::string& text) override { return p.telegram.edit && p.telegram.edit(chat, id, text); }
    void strip(const std::string& chat, int64_t id) override { if (p.telegram.strip) p.telegram.strip(chat, id); }
    bool send(const std::string& chat, const std::string& text) override { return p.telegram.send && p.telegram.send(chat, text, {}); }
  };
  std::string deskPath() const { return p_.dataDir + "/asks.txt"; }
  std::string callPath(size_t slot) const { return p_.dataDir + "/call" + std::to_string(slot) + ".txt"; }
  std::string telegramChat() const { return p_.telegram.send && p_.ownerChat ? p_.ownerChat() : std::string(); }
  std::string reservePath() const { return p_.dataDir + "/asks-numbers.txt"; }
  static std::string day(uint64_t at) { return at ? hosted::localTime((time_t)at, "%d %b %H:%M") : std::string(); }
  static std::string hm(uint64_t at) { return at ? hosted::localTime((time_t)at, "%H:%M") : std::string(); }
  AskKind kindOf(uint32_t n) const {
    for (const AskEntry& e : desk_.entries())
      if (e.n == n) return e.kind;
    return AskKind::Skill;
  }
  uint32_t numberOf(const std::string& call) const {
    for (const AskEntry& e : desk_.entries())
      if (e.kind == AskKind::Call && e.id == call) return e.n;
    return 0;
  }
  // What a restart cut: told where its card stands, his Telegram chat and the page, and kept in the conversation that asked for it.
  void tellCut() {
    for (const KeptCall& k : cut_) {
      const std::string line = "This instance restarted while \"" + agent::plain::askLine(agent::plain::keptTitle(k.tool), 120) +
                               "\" was running. It may have gone through: check before you repeat it.";
      const std::string to = telegramChat();
      if (p_.deliver) p_.deliver(p_.webChat, line);
      if (p_.deliver && !to.empty()) p_.deliver(to, line);
      p_.host->keepLine(k.chat, agent::plain::keptOutcome(k, numberOf(k.id), hm(vclock::epoch()), "", ""), std::string());
    }
    cut_.clear();
  }
  std::string routineList() {
    std::string out;
    if (p_.loops)
      p_.loops->eachRoutine([&](const nimbus::orch::LoopRecord& l) {
        out += (out.empty() ? "Your routines:\n- " : "\n- ") + agent::plain::askLine(l.name, 60) + " (" + l.id + ")";
        const uint32_t n = l.approved ? 0 : number(AskKind::Routine, l.id);
        if (!l.approved) out += ", waiting for your OK: send /loop approve " + (n ? std::to_string(n) : l.id);
        else if (!l.enabled) out += ", off";
      });
    return (out.empty() ? std::string("You have no routines.") : out) + "\nChange them on this instance's page under Routines.";
  }

  // ---- agent::plain::AskHost ---------------------------------------------------------------------
  void waiting(std::vector<AskThing>& out, uint32_t& unread) override {
    if (p_.skills) agent::plain::skillAsks(p_.skills->store(), out);
    if (p_.loops)
      p_.loops->eachRoutine([&](const nimbus::orch::LoopRecord& l) {
        if (l.createdBy == nimbus::orch::CreatedBy::Agent && !l.approved) agent::plain::routineAsk(l, who(l.chatId), out);
      });
    const std::vector<agent::plain::HeldMember> members = p_.members ? p_.members() : std::vector<agent::plain::HeldMember>();
    const bool read = p_.host->withNotes([&](nimbus::orch::notes::Notebook& nb) {
      bool all = agent::plain::noteAsks(nb, p_.host->ownerPrincipal(), "", "", out);
      for (const agent::plain::HeldMember& m : members)
        all &= agent::plain::noteAsks(nb, nimbus::orch::principalForRole(m.chatId, nimbus::orch::Role::User), m.chatId, m.label, out);
      return all;
    });
    if (!read) unread |= 1u << unsigned(AskKind::Note);
    if (p_.apps) p_.apps->waiting(out);
    calls_.waiting(out);
  }
  bool carryRoutine(const std::string& id, bool yes, std::string& line) {
    const bool done = yes ? p_.loops->approve(id) : p_.loops->cancel(id);
    line = !done ? "That routine isn't there any more."
                 : yes ? "Done. The routine is approved and runs on its schedule." : "Done. The routine is deleted.";
    return done;
  }
  bool carry(const AskEntry& e, bool yes, std::string& line) override {
    if (e.kind == AskKind::Skill && p_.skills) return agent::plain::carrySkill(p_.skills->store(), e.id, yes, line);
    if (e.kind == AskKind::Note)
      return p_.host->withNotes([&](nimbus::orch::notes::Notebook& nb) {
        return agent::plain::carryNote(nb, p_.host->ownerPrincipal(), e.id, yes, line);
      });
    if (e.kind == AskKind::Routine && p_.loops) return carryRoutine(e.id, yes, line);
    if (e.kind == AskKind::Server && p_.apps) return p_.apps->answer(e.id, yes, line);
    if (e.kind != AskKind::Call) return line = "This can't be answered here.", false;
    std::string answer;
    if (!calls_.carry(e.id, yes, line, answer)) return false;
    if (const KeptCall* k = calls_.find(e.id))
      p_.host->keepLine(k->chat, agent::plain::keptOutcome(*k, e.n, hm(vclock::epoch()), answer, answerFile(*k, e.n, answer)), std::string());
    return true;
  }
  // An app's words are from outside: kept in a file whose reading counts as that ("" for a tool of the instance's own).
  std::string answerFile(const KeptCall& k, uint32_t n, const std::string& answer) const {
    if (answer.empty() || nimbus::orch::mcp::serverOf(k.tool).empty() || !p_.keepAnswer) return std::string();
    const std::string name = "app-" + std::to_string(n) + ".txt";
    return p_.keepAnswer(name, answer, k.chat) ? "inbox/" + name : std::string();
  }
  std::string show(const AskEntry& e) override {
    if (e.kind == AskKind::Call) return calls_.show(e.id);
    if (e.kind == AskKind::Skill) return p_.skills ? agent::plain::skillAskText(p_.skills->store(), e.id) : std::string();
    std::string out;
    if (e.kind == AskKind::Routine && p_.loops)
      p_.loops->eachRoutine([&](const nimbus::orch::LoopRecord& l) {
        if (l.id == e.id) out = agent::plain::routineAskText(l, who(l.chatId));
      });
    return out;
  }
  bool mayHaveRun(const AskEntry& e) override { return calls_.mayHaveRun(e.id); }
  bool save(const std::string& file) override { return fsutil::writeFileAtomic(deskPath(), file); }
  std::string clock(uint64_t at) override { return hm(at); }
  uint32_t reserved() override {
    std::string n;
    return fsutil::readFile(reservePath(), n) ? (uint32_t)std::strtoul(n.c_str(), nullptr, 10) : 0;
  }
  bool reserve(uint32_t n) override { return fsutil::writeFileAtomic(reservePath(), std::to_string(n)); }

  // ---- both hosts ----------------------------------------------------------------------------------
  uint32_t random() override { return (uint32_t)rnd_(); }
  uint64_t now() override { return vclock::epoch(); }

  // ---- agent::plain::KeptHost ----------------------------------------------------------------------
  bool write(size_t slot, const std::string& blob) override { return fsutil::writeFileAtomic(callPath(slot), blob); }
  bool read(size_t slot, std::string& blob) override { return fsutil::readFile(callPath(slot), blob); }
  std::string listSum(const std::string& tool) override { return p_.apps ? p_.apps->listSum(tool) : std::string(); }
  std::string otherList(const std::string& tool) override { return p_.apps ? p_.apps->otherList(tool) : std::string(); }
  void said(const agent::plain::TurnCtx& t, const std::string& server, agent::plain::KeptIds& ids) override {
    agent::plain::readAnswers(t, server, ids);
  }
  agent::plain::KeptFact fact(const std::string& tool, const std::string& args) override {
    if (tool != "schedule") return agent::plain::keptFiles(args, p_.host->fileIo(), day);
    agent::plain::KeptFact out;
    ArduinoJson::JsonDocument a;
    (void)deserializeJson(a, args);
    if (p_.loops)
      p_.loops->eachRoutine([&](const nimbus::orch::LoopRecord& l) {
        if (l.id == (a["id"] | "")) out.shown = "It is now: " + agent::plain::keptValue(agent::plain::routineAskText(l, who(l.chatId))) + "\n";
      });
    return out;
  }
  std::string who(const std::string& chat) override { return p_.who ? p_.who(chat) : std::string(); }
  std::string closed(const KeptCall& k, const std::string&) override {
    return p_.host->reach(k.tool) ? std::string() : std::string("it can't be reached just now");
  }
  agent::plain::KeptRun run(const KeptCall& k, const std::string& args) override { return p_.host->runKept(k.chat, k.tool, args); }

  HostedAskParts p_;
  std::random_device rnd_;
  agent::plain::KeptCalls calls_;
  agent::plain::AskDesk desk_;
  agent::plain::TapCrowd crowd_;
  std::vector<KeptCall> cut_;   // what the last restart cut: told at the first pass
  bool dirty_ = true;
  static constexpr int kTries = 5;
  static constexpr uint64_t kAgainS = 20;
  int misses_ = 0;
  uint64_t lookedAt_ = 0, triedAt_ = 0;
};

}  // namespace nimbusd

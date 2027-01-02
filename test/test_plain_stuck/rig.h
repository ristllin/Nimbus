#pragma once
#include <unity.h>

#include <algorithm>
#include <cstdio>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "../support/tx_battery/driver.h"
#include "nimbus/harness/log.h"
#include "nimbus/harness/plain/unattended.h"
#include "nimbus/orch/tx/budget.h"
#include "nimbus/orch/tx/digest.h"

// test_plain_stuck/rig.h - one conversation on the real engine, its summaries and its card (lane E2-CURG). The body of a
// request is held to the floor's 85,000 B and the history to the owner's tightest setting, so a summary is due every few
// messages and a run of a hundred messages is quick. Messages carry a mark of their own ("M<n>."), so a test can say of
// every word where it is: in the request, in the summary's input, or named as left out.
namespace stuck {

namespace plain = agent::plain;
namespace tx = nimbus::orch::tx;
namespace sp = harness_test::scripted;

inline std::string markOf(int n) { return "M" + std::to_string(n) + "."; }
inline bool has(const std::string& hay, const std::string& needle) { return hay.find(needle) != std::string::npos; }

inline std::vector<std::string>& logLines() {
  static std::vector<std::string> lines;
  return lines;
}
inline size_t logged(const std::string& part) {
  size_t n = 0;
  for (const std::string& l : logLines()) n += has(l, part);
  return n;
}

struct Said {
  bool asked = false;      // a request went to the head
  bool delivered = false;  // the reply reached the person
  size_t body = 0;         // the biggest request of this message
  std::string status;      // the line the person got beside it
  std::string where;       // the turn's own status
};

class Talk {
 public:
  txb::Battery b;
  int said = 0;                       // messages so far
  std::vector<std::string> notes;     // the notes' marks, as stored
  uint64_t src = 9000;

  Talk() {
    b.bodyCapLimit = 85000;
    b.profile = tx::Profile::Tight;
    b.driverInHand = true;
    b.model.respondWith([](const sp::Recorded& r, size_t) {   // it reads the file when the newest words ask for it
      const auto& last = r.view.messages.back().blocks;
      const bool ask = std::any_of(last.begin(), last.end(), [](const sp::Block& v) { return has(v.text, "read the long file"); });
      return ask ? sp::call("read_file", R"({"path":"long.txt"})") : sp::say("ok");
    });
    b.summarizer.respondWith([this](const sp::Recorded& r, size_t) {
      summed += r.body;
      return sp::say("+F The person goes on, part " + std::to_string(++sums) + ".");
    });
  }
  std::string summed;   // everything the summarizer was given
  int sums = 0;

  void up() {
    if (!b.engine) TEST_ASSERT_TRUE(b.boot().ok());
  }
  void restart() { TEST_ASSERT_TRUE(b.powerCycle().ok()); }
  size_t cap() {
    tx::HeadBudget h;
    TEST_ASSERT_TRUE(tx::budgetFor(b.headKey(), b.profile, h).ok());
    return b.bodyCapLimit ? std::min<size_t>(h.bodyCap, b.bodyCapLimit) : h.bodyCap;
  }
  tx::ProfileMarks marks() {
    tx::HeadBudget h;
    TEST_ASSERT_TRUE(tx::budgetFor(b.headKey(), b.profile, h).ok());
    return h.marks;
  }

  // One message of his, numbered as the device numbers it (the engine gives the turn its number).
  Said say(const std::string& text) {
    up();
    b.advance(60);
    plain::TurnInput in;
    in.ctx = b.headCtx();
    in.src = {++src};
    in.text = text;
    return run(in);
  }
  // The next message, `bytes` long, with its mark.
  Said next(size_t bytes, const std::string& words = std::string()) {
    ++said;
    return say(markOf(said) + " " + words + std::string(bytes, 'x'));
  }
  // A turn nobody started (a helper's report).
  Said report(const std::string& text) {
    up();
    b.advance(60);
    plain::TurnInput in;
    in.ctx = b.headCtx();
    in.ctx.trigger = plain::Trigger::AgentResult;
    in.text = text;
    return run(in);
  }
  // A notice, a decided card, a routine's result: between the turns.
  void note(const std::string& words, tx::NoteClass cls = tx::NoteClass::Notice) {
    up();
    TEST_ASSERT_TRUE(plain::appendNote(*b.engine, words, b.epoch, cls).ok());
    notes.push_back(words);
  }

  // His /compact, as the binding steps it, and its answer kept as a notice, as every device line is.
  void compact() {
    up();
    TEST_ASSERT_TRUE(b.turnDriver->requestManual());
    for (int i = 0; i < 12 && b.turnDriver->manualPending(); ++i) idle(0);
    TEST_ASSERT_FALSE(b.turnDriver->manualPending());
    note("The conversation is summarized.");
  }
  // The quiet minutes after a message: a summary that is due is written then, between two turns.
  void idle(uint32_t quietS = 900) {
    up();
    b.advance(quietS);
    plain::IdleOutcome o;
    TEST_ASSERT_TRUE(b.idle(o, quietS).ok());
  }

  std::vector<tx::Item> stored() const {
    std::vector<tx::Item> out;
    TEST_ASSERT_TRUE(b.stored(out).ok());
    return out;
  }
  size_t folds() const {
    size_t n = 0;
    for (const tx::Item& it : stored()) n += it.kind == tx::ItemKind::Digest;
    return n;
  }
  uint32_t turnOfLast() const {
    tx::ArenaEntry e;
    TEST_ASSERT_TRUE(b.arena->count() && b.arena->header(b.arena->count() - 1, e).ok());
    return e.turn;
  }
  uint32_t newestReal() const {   // the highest number any real turn has on the card
    uint32_t n = 0;
    for (const tx::Item& it : stored())
      if (it.kind == tx::ItemKind::User || it.kind == tx::ItemKind::TurnOpen) n = std::max(n, it.turn);
    return n;
  }
  const std::string& lastBody() const { return b.model.last().body; }

  // A line exactly as it is given, onto the card (what an earlier version or a fault left there).
  void raw(tx::Item it) {
    std::string line;
    TEST_ASSERT_TRUE(tx::encodeLine(it, line).ok());
    rawLine(line);
  }
  void rawLine(const std::string& line) {
    std::string dir;
    TEST_ASSERT_TRUE(tx::txDir(b.chatKey, dir).ok());
    const std::vector<std::string> segs = b.files.segments(dir);
    b.files.files[segs.empty() ? dir + "/seg-000001.jsonl" : segs.back()] += line;
  }

 private:
  Said run(const plain::TurnInput& in) {
    plain::TurnOutcome out;
    Said s;
    const size_t before = b.model.requests().size();
    const tx::Status st = b.engine->runTurn(in, out);
    s.where = st.ok() ? "" : std::string(tx::errSlug(st.err)) + "@" + (st.where ? st.where : "");
    s.delivered = out.delivered && !out.text.empty();
    s.status = out.statusText;
    for (size_t i = before; i < b.model.requests().size(); ++i) s.body = std::max(s.body, b.model.requests()[i].body.size());
    s.asked = b.model.requests().size() > before;
    return s;
  }
};

// A short message is answered: a request went out, inside its cap, the reply arrived, and no line about a size or a fault.
inline void mustAnswer(const Said& s, size_t cap, const std::string& what) {
  const std::string why = what + ": asked " + std::to_string(s.asked) + ", delivered " + std::to_string(s.delivered) + ", body " +
                          std::to_string(s.body) + " of " + std::to_string(cap) + ", said \"" + s.status + "\" " + s.where;
  TEST_ASSERT_TRUE_MESSAGE(s.asked && s.delivered && s.status.empty() && s.where.empty(), why.c_str());
  TEST_ASSERT_TRUE_MESSAGE(s.body <= cap, why.c_str());
}

}  // namespace stuck

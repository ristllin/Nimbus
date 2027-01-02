#pragma once
#include <fstream>
#include <iterator>

#include "../support/cache_prefix.h"
#include "rig.h"

// test_plain_stuck/cards.h - conversations as they already stand on a card (lane E2-CURG).
//
// test/support/fixtures/stuck_chat_v6_5_1 is a card v6.5.1 wrote by its own code (a git archive copy of 56af470c8, this lane's
// rig on it): ten messages, /compact, three more, /compact again, then messages until the conversation was refused for good
// (M35, M36 and M37 got "that was too much to send at once"). The words are invented. v6.0.1 (e73490a40) writes the same
// fields and gets stuck at the same message.
namespace stuck {

inline std::string fixture(const std::string& name) {
  std::ifstream f("test/support/fixtures/stuck_chat_v6_5_1/" + name, std::ios::binary);
  TEST_ASSERT_TRUE_MESSAGE(f.good(), name.c_str());
  return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// A conversation on the card of v6.5.1, at the size that version was held to. head.json too, or left to be found again.
inline std::string layStuckCard(Talk& t, bool headFile) {
  std::string dir;
  TEST_ASSERT_TRUE(tx::txDir(t.b.chatKey, dir).ok());
  const std::string seg = fixture("seg-000001.jsonl");
  t.b.files.files[dir + "/seg-000001.jsonl"] = seg;
  if (headFile) t.b.files.files[dir + "/head.json"] = fixture("head.json");
  t.b.bodyCapLimit = 30000;
  t.b.advance(3600);
  t.said = 37;
  t.src = 9100;
  return seg;
}
inline const std::string& firstSegment(const Talk& t) {
  std::string dir;
  TEST_ASSERT_TRUE(tx::txDir(t.b.chatKey, dir).ok());
  return t.b.files.files.at(dir + "/seg-000001.jsonl");
}

// ---- a card drawn at random, with what faults and earlier versions leave there ----------------------------------------------

class OddCard {
 public:
  explicit OddCard(uint32_t seed) : rng_(seed) {}
  std::string out;
  int messages = 0;   // its messages whose line is whole

  void build(int turns) {
    for (int i = 0; i < turns; ++i) {
      turn_ = numberAfter(turn_);
      message();
      if (chance(4)) between();
    }
  }

 private:
  std::mt19937 rng_;
  uint64_t q_ = 0, t_ = txb::kT0 - 86400;
  uint32_t turn_ = 0, highest_ = 0;

  bool chance(uint32_t oneIn) { return rng_() % oneIn == 0; }
  // The next turn's number: as it should be, or the same again, a lower one, none, or far ahead.
  uint32_t numberAfter(uint32_t last) {
    const uint32_t d = rng_() % 16;
    uint32_t n = highest_ + 1;
    if (d == 0) n = last;
    if (d == 1) n = 1 + rng_() % std::max<uint32_t>(highest_, 1);
    if (d == 2) n = 0;
    if (d == 3) n = highest_ + 2 + rng_() % 500;
    highest_ = std::max(highest_, n);
    return n;
  }
  tx::Item item(tx::ItemKind k, uint32_t turn) {
    tx::Item it;
    it.q = ++q_;
    it.kind = k;
    it.turn = turn;
    it.t = t_ += 5;
    return it;
  }
  // A line; now and then cut in the middle, with the next one behind it on the same line or not. True when it is whole.
  bool put(const tx::Item& it) {
    std::string line;
    TEST_ASSERT_TRUE(tx::encodeLine(it, line).ok());
    const bool cut = chance(40);
    if (cut) line = line.substr(0, 1 + rng_() % (line.size() - 1)) + (chance(2) ? "\n" : "");
    out += line;
    return !cut;
  }
  void message() {
    tx::Item u = item(tx::ItemKind::User, turn_);
    u.x = "old message " + std::string(300 + rng_() % 1800, 'o');
    u.src = {q_};
    messages += put(u);
    tx::Item open = item(tx::ItemKind::TurnOpen, turn_);
    open.trigger = "owner";
    if (!chance(12)) put(open);
    if (chance(5)) call();
    tx::Item a = item(tx::ItemKind::Assistant, turn_);
    a.x = "old answer";
    a.fin = true;
    if (!chance(12)) put(a);
    if (!chance(8)) put(item(tx::ItemKind::TurnEnd, turn_));
  }
  void call() {
    tx::Item c = item(tx::ItemKind::Call, turn_);
    c.id = "toolu_" + std::to_string(q_);
    c.n = "write_file";
    c.args = R"({"path":"a.txt","text":"a"})";
    put(c);
    tx::Item i = item(tx::ItemKind::Intent, turn_);
    i.id = c.id;
    i.n = c.n;
    if (chance(2)) put(i);
    tx::Item r = item(tx::ItemKind::Result, turn_);
    r.id = c.id;
    r.n = c.n;
    r.x = "wrote a.txt";
    if (!chance(4)) put(r);
  }
  // What stands between two turns: notes with any number (many in a row now and then), a list of results shown as stubs, or a
  // summary of whatever stands before some earlier place.
  void between() {
    const uint32_t d = rng_() % 6;
    if (d == 4) {
      tx::Item x = item(tx::ItemKind::PointerMove, 0);
      x.why = "tool-fold";
      x.sup = {1 + rng_() % q_};
      put(x);
    } else if (d == 5) {
      tx::DigestEntry g;
      g.day = "2026-11-16";
      g.text = "What was said before.";
      g.thru = 1 + rng_() % q_;
      g.q = ++q_;
      tx::Item s;
      TEST_ASSERT_TRUE(tx::digestItem(g, 0, t_, s).ok());
      put(s);
    }
    for (uint32_t n = chance(6) ? 60 : rng_() % 3; n > 0; --n) {
      tx::Item h = item(tx::ItemKind::DeviceNote, chance(2) ? 1 : rng_() % (highest_ + 2));
      h.x = "[device] something happened";
      h.note = chance(3) ? tx::NoteClass::Routine : tx::NoteClass::Notice;
      put(h);
    }
  }
};

}  // namespace stuck

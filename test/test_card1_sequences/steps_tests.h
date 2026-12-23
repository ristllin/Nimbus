#pragma once
// Lane E2-SML3 (U9, U10): what a /clear closed stays closed, whatever the card did. Every sequence of these steps, with the
// day rows, the held rows and the /clear rows the device writes: a message answered (T), one a device line answered, which
// waits for the import (H), a /clear (C), a start without the card (N), one with it (Y); then a start with the card and a
// question. What the request may hold is worked out beside it, from the rules alone:
//   - a /clear empties the current conversation of the tier it was sent on;
//   - at a start with the card its own conversation stays current when it holds anything (ruling 133 item 4); else a /clear
//     made without the card is carried out on it, and what was said after that /clear goes on; with no such /clear the day's
//     talk goes on after what waits on the card.
// Included by main.cpp after its Run.
namespace steps {

const char* const kSentTags = "via:telegram,e2h";   // a text sent here from another chat (sentRowTags)

struct Life {
  Device dev;
  bool evidence = true;      // a start without the card knows that one holds the memories
  bool sentText = false;     // H: a text sent here from another chat, not his own message
  bool dropped = false;      // the binding was let go (leaveToImport): the next message boots it
  std::set<std::string> card, flash;   // what each tier's current conversation may show
  std::set<std::string> said;          // of those, what an answered turn stored (it must be there)
  bool clearedOnFlash = false, settled = false;
  int words = 0;
  std::string err;

  Life() { dev.flashOld.next = 1; }    // the internal flash's own store counts from its start (memory_subsystem.cpp)
  tx::TxFiles& tier() { return dev.onFlash ? (tx::TxFiles&)dev.flashFiles : (tx::TxFiles&)dev.files; }
  std::set<std::string>& shows() { return dev.onFlash ? flash : card; }
  std::string key() {
    uint32_t g = 0;
    if (plain::readGeneration(tier(), kChat, g) == plain::GenRead::Unknown) err = "a number does not read";
    return keyOf(g);
  }
  uint64_t row(const char* role, const std::string& text, const std::string& tags) {
    OldEngine& e = dev.onFlash ? dev.flashOld : dev.old;
    e.row(role, orch::MsgKind::Message, text, (uint32_t)(kEpoch0 / 3600), tx::engine2RowTags(role, tags));
    return e.next - 1;
  }
  void boot() {
    dropped = false;
    if (!dev.boot(key()).ok()) err = "a start failed";
  }
  void ask(const std::string& text) {
    if (dropped) boot();
    const uint64_t m = row("user", text, plain::ownerRowTags("Owner", true));
    dev.answer = "Noted.";
    if (!dev.say(text, m).ok()) err = "a turn failed";
    row("assistant", "Noted.", "e2,turn:m00000100");
  }
  std::string word() { return "plum" + std::to_string(words++) + "q"; }
  void turn() {
    const std::string w = word();
    ask("the word is " + w);
    shows().insert(w);
    said.insert(w);
  }
  void held() {
    const std::string w = word();
    row(sentText ? "assistant" : "user", "the word is " + w, sentText ? kSentTags : plain::ownerRowTags("Owner", false));
    shows().insert(w);
    dropped = true;
  }
  void clear() {   // clearChat: the number, the row, the new conversation's start
    uint32_t g = 0, n = 0;
    (void)plain::readGeneration(tier(), kChat, g);
    if (!plain::freeGeneration(tier(), kChat, g, n) || !plain::storeGeneration(tier(), kChat, n)) err = "a /clear was refused";
    row("system", "Conversation cleared.", "ev:clear,e2");
    shows().clear();
    clearedOnFlash = clearedOnFlash || dev.onFlash;
    boot();
  }
  void withoutCard() {
    dev.onFlash = true;
    dev.held = evidence;
    boot();
  }
  // carryFlashOnce, before any chat boots on the card.
  void withCard() {
    if (dev.onFlash) {
      settle();
      carry();
    }
    dev.onFlash = dev.held = false;
    boot();
  }
  // What the card's current conversation may show once the flash tier has gone to it.
  void settle() {
    const bool own = !segsOf(dev.card, keyOnCard()).empty();
    if (!own && clearedOnFlash) card.clear();
    if (!own) card.insert(flash.begin(), flash.end());
    flash.clear();
    clearedOnFlash = false;
  }
  // The card takes `writes` writes of the carry, the internal flash gives up `removals` files, then no more: the power goes
  // (the next start finishes it), or that start goes on as it is and he asks something in it (`goesOn`).
  std::string cutCarry(int writes, int removals, bool goesOn) {
    settle();
    dev.card.writesLeft = writes;
    dev.flash.removesLeft = removals;
    (void)plain::carryConversations(dev.flashFiles, dev.files, foldersOf(dev.flash), askOn(dev));
    dev.card.writesLeft = dev.flash.removesLeft = -1;
    std::string bad;
    if (goesOn) {
      dev.onFlash = dev.held = false;
      boot();
      ask("hm?");
      bad = wrong(/*all=*/false);
      settled = true;   // that question is the card's own conversation now: a talk still on flash goes in closed
    }
    dev.onFlash = true;
    carry();
    dev.onFlash = dev.held = false;
    boot();
    return bad;
  }
  std::string keyOnCard() {
    uint32_t g = 0;
    (void)plain::readGeneration(dev.files, kChat, g);
    return keyOf(g);
  }
  void carry() {
    const plain::CarryReport r = plain::carryConversations(dev.flashFiles, dev.files, foldersOf(dev.flash), askOn(dev));
    if (r.kept) err = "something stayed on the internal flash";
  }
  void step(char s) {
    switch (s) {
      case 'T': return turn();
      case 'H': return held();
      case 'C': return clear();
      case 'N': return withoutCard();
      default: return withCard();
    }
  }
  // The start with the card and the question at the end; what is wrong with the request, "" when nothing is.
  std::string finish() {
    withCard();
    ask("and now?");
    return wrong(!settled);
  }
  // `all`: what an answered turn stored must be there too.
  std::string wrong(bool all) {
    const std::string body = dev.lastBody();
    std::string bad = err;
    for (int i = 0; i < words; ++i) {
      const std::string w = "plum" + std::to_string(i) + "q";
      const size_t n = count(body, w);
      if (n && !card.count(w)) bad += " " + w + " came back";
      if (n > 1) bad += " " + w + " is there " + std::to_string(n) + " times";
      if (all && !n && card.count(w) && said.count(w)) bad += " " + w + " is missing";
    }
    return bad;
  }
};

struct Kinds {
  int sequences = 0, bad = 0;
  std::map<std::string, int> why;   // the kind of fault, with how often
};

// Every sequence of `length` steps that holds a /clear and a start without the card.
Kinds every(int length, bool evidence, bool sentText, bool seen) {
  static const char kSteps[] = {'T', 'H', 'C', 'N', 'Y'};
  Kinds k;
  int total = 1;
  for (int i = 0; i < length; ++i) total *= 5;
  for (int id = 0; id < total; ++id) {
    std::string seq;
    for (int i = 0, x = id; i < length; ++i, x /= 5) seq += kSteps[x % 5];
    if (seq.find('C') == std::string::npos || seq.find('N') == std::string::npos) continue;
    Life l;
    l.evidence = evidence;
    l.sentText = sentText;
    if (seen) l.boot();   // else the chat's first message comes with the sequence
    else l.dropped = true;
    for (const char s : seq) l.step(s);
    const std::string bad = l.finish();
    ++k.sequences;
    if (bad.empty()) continue;
    if (++k.bad <= 12) std::printf("  %s:%s\n", seq.c_str(), bad.c_str());
    for (const char* kind : {"came back", "times", "missing", "failed", "refused", "stayed", "read"})
      if (has(bad, kind)) ++k.why[kind];
  }
  std::string why;
  for (const auto& w : k.why) why += ", " + w.first + " " + std::to_string(w.second);
  std::printf("CARD1 steps=%d evidence=%d sent=%d seen=%d sequences=%d bad=%d%s\n", length, evidence, sentText, seen, k.sequences, k.bad, why.c_str());
  return k;
}

// Up to four steps here; NIMBUS_CARD1_STEPS=6 runs the 1,320 of five and the 8,162 of six as well, each in eight variants.
static void test_card1_what_a_clear_closed_stays_closed() {
  const char* more = std::getenv("NIMBUS_CARD1_STEPS");
  const int longest = more ? std::atoi(more) : 4;
  int bad = 0;
  for (int length = 2; length <= longest; ++length)
    for (const bool evidence : {true, false})
      for (const bool sentText : {false, true})
        for (const bool seen : {true, false})
          if (more || length < 4 || sentText == (evidence == seen)) bad += every(length, evidence, sentText, seen).bad;
  TEST_ASSERT_EQUAL(0, bad);
}

// The same when the way to the card is cut short, at every write of it and at every removal. The first write is the number
// of the fresh conversation: a card that refuses that one and then takes the import's has not carried the /clear out.
static void test_card1_a_carry_cut_short_brings_nothing_back() {
  int runs = 0, bad = 0;
  for (const char* seq : {"HNC", "HNCT", "CHNTC", "CHNTCT", "NTC", "NTCT", "CNTCT", "HCHNTCTC", "CNTCTCT", "THNTC"})
    for (const bool goesOn : {false, true})
      for (int cut = goesOn ? 1 : 0; cut < 34; ++cut) {
        Life l;
        l.boot();
        for (const char* s = seq; *s; ++s) l.step(*s);
        std::string why = cut < 24 ? l.cutCarry(cut, -1, goesOn) : l.cutCarry(-1, cut - 24, goesOn);
        why += l.finish();
        ++runs;
        if (why.empty()) continue;
        if (++bad <= 20) std::printf("  cut %d%s %s:%s\n", cut, goesOn ? ", it goes on" : "", seq, why.c_str());
      }
  std::printf("CARD1 cuts=%d bad=%d\n", runs, bad);
  TEST_ASSERT_EQUAL(0, bad);
}

void run() {
  RUN_TEST(test_card1_what_a_clear_closed_stays_closed);
  RUN_TEST(test_card1_a_carry_cut_short_brings_nothing_back);
}

}  // namespace steps

// test_plain_asks - the one table of everything that waits for the owner (lane E2-ASK2, plain/asks.h): a number is used once,
// also after a restart; a yes counts for exactly what was shown; a tap of an older message, a second tap and a number of
// another kind change nothing.
#include <unity.h>

#include <algorithm>
#include <map>
#include <string>
#include <vector>

#include "nimbus/harness/plain/ask_words.h"
#include "nimbus/harness/plain/asks.h"
#include "nimbus/orch/deliver_text.h"   // kTelegramPartBytes

namespace plain = agent::plain;
using plain::AskKind;
using plain::AskState;
using nimbus::net::TgButtons;

namespace {

struct Host : plain::AskHost {
  std::vector<plain::AskThing> things;
  uint32_t unreadable = 0;
  std::vector<std::string> ran;   // "yes skill brew"
  bool works = true, saves = true;
  std::string file;
  int writes = 0;
  uint32_t seed = 7;
  uint64_t time = 1000;

  void waiting(std::vector<plain::AskThing>& out, uint32_t& unread) override {
    unread = unreadable;
    for (const auto& t : things)
      if (!(unreadable & (1u << unsigned(t.kind)))) out.push_back(t);
  }
  bool carry(const plain::AskEntry& e, bool yes, std::string& line) override {
    line = works ? "Done." : "Couldn't store that.";
    if (!works) return false;
    ran.push_back(std::string(yes ? "yes " : "no ") + plain::askKindRow(e.kind).noun + " " + e.id);
    for (size_t i = 0; i < things.size(); ++i)
      if (things[i].kind == e.kind && things[i].id == e.id) {
        things.erase(things.begin() + long(i));
        break;
      }
    return true;
  }
  std::string whole;   // behind Show, when it is set
  std::string show(const plain::AskEntry& e) override { return whole.empty() ? "the whole text of " + e.id : whole; }
  bool sent = false;     // the call that left the list may have gone through
  bool mayHaveRun(const plain::AskEntry&) override { return sent; }
  uint32_t second = 0;   // the counter's second place
  int ahead = 0;
  uint32_t reserved() override { return second; }
  bool reserve(uint32_t n) override { return second = n, ++ahead; }
  bool save(const std::string& f) override {
    ++writes;
    if (saves) file = f;
    return saves;
  }
  uint32_t random() override { return seed = seed * 1103515245u + 12345u, seed >> 8; }
  uint64_t now() override { return time; }
  std::string clock(uint64_t) override { return "14:03"; }

  void put(AskKind k, const std::string& id, const std::string& body) {
    for (auto& t : things)
      if (t.kind == k && t.id == id) return void(t.body = body);
    plain::AskThing t;
    t.kind = k, t.id = id, t.body = body, t.text = "The assistant wants " + id + ".";
    things.push_back(t);
  }
};

// Every message that is due, sent.
std::vector<plain::AskCard> send(plain::AskDesk& d) {
  std::vector<plain::AskCard> out;
  d.scan();
  plain::AskCard c;
  while (d.next(c)) out.push_back(c), d.told(c.n);
  return out;
}
std::string data(const plain::AskCard& c, char answer) { return nimbus::net::tgTapData(answer, c.buttons); }
const AskKind kSkill = AskKind::Skill, kRoutine = AskKind::Routine;

}  // namespace

void setUp() {}
void tearDown() {}

static void test_a_number_answers_and_a_name_goes_on_working() {
  Host h;
  plain::AskDesk d(h);
  h.put(kSkill, "brew", "v1");
  h.put(kRoutine, "lp1", "r1");
  const auto cards = send(d);
  TEST_ASSERT_EQUAL(2, cards.size());
  TEST_ASSERT_EQUAL(1, cards[0].n);
  TEST_ASSERT_TRUE(cards[0].text.find("/ok 1") != std::string::npos);
  TEST_ASSERT_EQUAL_STRING("Done.", d.answer(&kSkill, "1", true).c_str());
  TEST_ASSERT_EQUAL_STRING("Done.", d.answer(&kRoutine, "lp1", false).c_str());
  TEST_ASSERT_EQUAL(2, h.ran.size());
  TEST_ASSERT_EQUAL_STRING("yes a skill brew", h.ran[0].c_str());
  TEST_ASSERT_EQUAL_STRING("no a routine lp1", h.ran[1].c_str());
  TEST_ASSERT_TRUE(send(d).empty());
}

// The safety fault: a newer proposal under the same name was approved by the older message.
static void test_a_changed_thing_is_not_approved_by_the_old_number_name_or_button() {
  Host h;
  plain::AskDesk d(h);
  h.put(kSkill, "brew", "v1");
  const auto first = send(d);
  h.put(kSkill, "brew", "v2");
  const std::string byNumber = d.answer(&kSkill, "1", true);
  TEST_ASSERT_TRUE_MESSAGE(byNumber.find("number 2 now, and its message follows") != std::string::npos, byNumber.c_str());
  // The new one's message did not go out yet: no typed yes approves it, by its new number or its name, in a list or not.
  for (const bool listed : {false, true}) {
    if (listed) TEST_ASSERT_EQUAL(2, d.listed(kSkill, "brew"));
    for (const std::string& line : {d.answer(&kSkill, "2", true), d.answer(nullptr, "2", true), d.answer(&kSkill, "brew", true)})
      TEST_ASSERT_TRUE_MESSAGE(line.find("Nothing was approved") == 0 && line.find("its message follows") != std::string::npos, line.c_str());
  }
  TEST_ASSERT_TRUE(h.ran.empty());
  const auto second = send(d);
  TEST_ASSERT_EQUAL(1, second.size());
  TEST_ASSERT_TRUE(d.answer(&kSkill, "1", true).find("number 2 now: /skill approve 2") != std::string::npos);
  TEST_ASSERT_EQUAL(2, second[0].n);
  TEST_ASSERT_TRUE(d.answer(&kSkill, "brew", true).find("changed since the first message") != std::string::npos);
  const plain::AskTap t = d.tap(data(first[0], 'a'));
  TEST_ASSERT_TRUE(t.strip && t.edit.empty());
  TEST_ASSERT_TRUE(h.ran.empty());
  TEST_ASSERT_EQUAL_STRING("Approved.", d.tap(data(second[0], 'a')).toast.c_str());
  TEST_ASSERT_EQUAL(1, h.ran.size());
}

// Lane E2-CURF: "its message follows" is a promise. The card he asked for says so, so no quiet hour holds it, and it goes before
// an older one that nobody asked for.
static void test_the_message_he_asked_for_is_marked_and_goes_first() {
  for (const bool restart : {false, true}) {
    Host h;
    plain::AskDesk d(h);
    h.put(kRoutine, "lp1", "r1");
    h.put(kSkill, "brew", "v1");
    d.scan();
    plain::AskCard c;
    TEST_ASSERT_TRUE(d.next(c) && c.n == 1 && !c.asked);
    TEST_ASSERT_TRUE(d.answer(nullptr, "2", true).find("its message follows") != std::string::npos);
    plain::AskDesk later(h);
    if (restart) later.load(h.file, true), later.scan();
    plain::AskDesk& now = restart ? later : d;
    TEST_ASSERT_TRUE(now.next(c));
    TEST_ASSERT_EQUAL(2, c.n);
    TEST_ASSERT_TRUE(c.asked);
    TEST_ASSERT_TRUE(now.next(c) && c.n == 2 && c.asked);   // it did not go out: still asked for
    now.told(2);
    TEST_ASSERT_TRUE(now.next(c) && c.n == 1 && !c.asked);
    TEST_ASSERT_EQUAL_STRING("Done.", now.answer(nullptr, "2", true).c_str());
    TEST_ASSERT_TRUE(now.next(c) && c.n == 1 && !c.asked);
  }
}

// The same when the answer is that it has another number now, typed or by the old button.
static void test_the_message_of_a_changed_thing_is_asked_for_too() {
  for (const bool tapped : {false, true}) {
    Host h;
    plain::AskDesk d(h);
    h.put(kSkill, "brew", "v1");
    const auto first = send(d);
    h.put(kSkill, "brew", "v2");
    d.scan();
    plain::AskCard c;
    TEST_ASSERT_TRUE(d.next(c) && c.n == 2 && !c.asked);   // nobody asked yet: it may wait for the morning
    const std::string line = tapped ? d.tap(data(first[0], 'a')).toast : d.answer(nullptr, "1", true);
    TEST_ASSERT_TRUE_MESSAGE(line.find("number 2 now, and its message follows") != std::string::npos, line.c_str());
    TEST_ASSERT_TRUE(d.next(c) && c.n == 2 && c.asked);
    d.told(2);
    TEST_ASSERT_FALSE(d.next(c));
  }
}

// Round 2: another Admin types it. The card goes to the owner's chat, who did not ask: it waits there as every other does, and
// the one who typed reads where it goes.
static void test_another_admin_asks_for_no_message_in_the_owners_chat() {
  const char kWhere[] = "goes to the owner's chat. In quiet hours it waits.";
  Host h;
  plain::AskDesk d(h);
  h.put(kSkill, "brew", "v1");
  h.put(kRoutine, "lp1", "r1");
  d.scan();
  plain::AskCard c;
  std::string line = d.answer(nullptr, "1", true, /*here=*/false);
  TEST_ASSERT_TRUE_MESSAGE(line.find("Nothing was approved") == 0 && line.find(kWhere) != std::string::npos && line.find("follows") == std::string::npos, line.c_str());
  TEST_ASSERT_TRUE(d.next(c) && c.n == 1 && !c.asked);
  (void)d.answer(nullptr, "2", true);   // the owner asks for his: that one goes first, and is no notice
  (void)d.answer(nullptr, "2", true, false);   // ...which nobody else takes back
  TEST_ASSERT_TRUE(d.next(c) && c.n == 2 && c.asked);
  (void)send(d);
  h.put(kSkill, "brew", "v2");
  line = d.answer(&kSkill, "1", true, false);
  TEST_ASSERT_TRUE_MESSAGE(line.find("number 3 now") != std::string::npos && line.find(kWhere) != std::string::npos, line.c_str());
  TEST_ASSERT_TRUE(d.next(c) && c.n == 3 && !c.asked && h.ran.empty());
}

// The whole of a long one: the same. One the owner asks for does not wait behind it.
static void test_another_admin_asks_for_no_whole_text_in_the_owners_chat() {
  Host h;
  plain::AskDesk d(h);
  h.put(kSkill, "bake", "v1");
  h.things.back().partly = true;
  h.put(kSkill, "fry", "v1");
  (void)send(d);
  plain::AskCard c;
  const std::string line = d.answer(nullptr, "1", true, false);
  TEST_ASSERT_TRUE_MESSAGE(line.find("Nothing was approved yet: it's too long") == 0 && line.find("goes to the owner's chat. In quiet hours it waits.") != std::string::npos, line.c_str());
  TEST_ASSERT_TRUE(d.next(c) && c.n == 1 && !c.asked && c.text.find("the whole text of bake") == 0);
  h.put(kSkill, "fry", "v2");
  TEST_ASSERT_TRUE(d.answer(nullptr, "2", true).find("its message follows") != std::string::npos);
  TEST_ASSERT_TRUE(d.next(c) && c.n == 3 && c.asked);
  TEST_ASSERT_TRUE(h.ran.empty());
}

// It changes again before the promised message could go out: the promise goes on to the new one.
static void test_a_promised_message_follows_though_it_changed() {
  Host h;
  plain::AskDesk d(h);
  h.put(kSkill, "brew", "v1");
  d.scan();
  TEST_ASSERT_TRUE(d.answer(nullptr, "1", true).find("its message follows") != std::string::npos);
  h.put(kSkill, "brew", "v2");
  d.scan();
  plain::AskCard c;
  TEST_ASSERT_TRUE(d.next(c) && c.n == 2 && c.asked);
  d.told(2);
  h.put(kSkill, "brew", "v3");
  d.scan();
  TEST_ASSERT_TRUE(d.next(c) && c.n == 3 && !c.asked);   // it was kept: this one is a notice again
}

static void test_a_name_nobody_was_shown_is_not_approved() {
  Host h;
  plain::AskDesk d(h);
  h.put(kSkill, "brew", "v1");
  TEST_ASSERT_TRUE(d.answer(&kSkill, "brew", true).find("haven't been shown") != std::string::npos);
  TEST_ASSERT_EQUAL(1, d.listed(kSkill, "brew"));   // its line in /skill list names it, and its message shows it
  TEST_ASSERT_TRUE(d.answer(&kSkill, "brew", true).find("its message follows") != std::string::npos);
  TEST_ASSERT_EQUAL(1, send(d).size());
  TEST_ASSERT_EQUAL_STRING("Done.", d.answer(&kSkill, "brew", true).c_str());
  TEST_ASSERT_EQUAL_STRING("", d.answer(&kSkill, "other", true).c_str());   // nothing of ours: the store's own words
}

static void test_a_number_is_never_used_twice_also_after_a_restart() {
  Host h;
  {
    plain::AskDesk d(h);
    h.put(AskKind::Download, "1", "https://a");
    TEST_ASSERT_EQUAL(1, send(d)[0].n);
    (void)d.answer(nullptr, "1", true);
  }
  h.things.clear();
  plain::AskDesk d(h);   // restarted: the downloads' own ids begin at 1 again
  d.load(h.file, true);
  h.put(AskKind::Download, "1", "https://b");
  TEST_ASSERT_EQUAL(2, send(d)[0].n);
  TEST_ASSERT_TRUE(d.answer(nullptr, "1", true).find("already approved at 14:03") != std::string::npos);
  TEST_ASSERT_EQUAL(1, h.ran.size());

}

// The desk's file is lost, or does not read: no number that he may have seen on a card comes again, and nothing old is hushed up.
static void test_a_lost_file_gives_no_number_twice() {
  Host h;
  uint32_t highest = 0;
  {
    plain::AskDesk d(h);
    for (int i = 0; i < 40; ++i) {
      h.put(kSkill, "brew", "v" + std::to_string(i));
      highest = send(d)[0].n;
    }
  }
  TEST_ASSERT_EQUAL(40, highest);
  TEST_ASSERT_TRUE_MESSAGE(h.ahead <= 4, "one write there for many cards");
  const std::string torn = h.file.substr(0, h.file.size() - 1);
  for (const bool there : {false, true}) {
    plain::AskDesk d(h);
    d.load(there ? torn : std::string(), there);
    const auto cards = send(d);
    TEST_ASSERT_EQUAL_MESSAGE(1, cards.size(), "told again: nobody knows whether he was");
    TEST_ASSERT_TRUE(cards[0].n > highest);
    TEST_ASSERT_EQUAL_STRING("Nothing is waiting with number 40.", d.answer(nullptr, "40", true).c_str());
    highest = cards[0].n;
  }
  TEST_ASSERT_TRUE(h.ran.empty());
  h.second = 0;   // from a version that had no second place
  plain::AskDesk d(h);
  d.load(torn, true);
  TEST_ASSERT_TRUE(send(d)[0].n >= 1000);
}

static void test_an_open_card_lives_over_a_restart_and_is_not_sent_again() {
  Host h;
  plain::AskCard c;
  {
    plain::AskDesk d(h);
    h.put(kSkill, "brew", "v1");
    c = send(d)[0];
  }
  plain::AskDesk d(h);
  d.load(h.file, true);
  TEST_ASSERT_TRUE(send(d).empty());
  const plain::AskTap t = d.tap(data(c, 'a'));
  TEST_ASSERT_EQUAL_STRING("The assistant wants brew.\n\nApproved 14:03.", t.edit.c_str());
}

static void test_no_number_is_shown_that_is_not_stored() {
  Host h;
  plain::AskDesk d(h);
  h.saves = false;
  h.put(kSkill, "brew", "v1");
  TEST_ASSERT_TRUE(send(d).empty());
  TEST_ASSERT_TRUE(d.answer(&kSkill, "brew", true).find("nothing was done") != std::string::npos);
  TEST_ASSERT_TRUE(h.ran.empty());
  h.saves = true;
  TEST_ASSERT_EQUAL(1, send(d)[0].n);
}

static void test_a_number_of_another_kind_names_the_command() {
  Host h;
  plain::AskDesk d(h);
  h.put(AskKind::Note, "p1", "tea: green");
  (void)send(d);
  TEST_ASSERT_EQUAL_STRING("Number 1 is a note. To answer it, send /prefs approve note 1.", d.answer(&kSkill, "1", true).c_str());
  TEST_ASSERT_TRUE(h.ran.empty());
  TEST_ASSERT_EQUAL_STRING("Nothing is waiting with number 9.", d.answer(nullptr, "9", true).c_str());
  TEST_ASSERT_EQUAL_STRING(plain::askUsage().c_str(), d.answer(nullptr, "", true).c_str());
  TEST_ASSERT_EQUAL_STRING("Done.", d.answer(nullptr, "1", true).c_str());
}

static void test_taps() {
  Host h;
  plain::AskDesk d(h);
  h.put(kSkill, "brew", "v1");
  const plain::AskCard c = send(d)[0];
  TEST_ASSERT_EQUAL_STRING("the whole text of brew", d.tap(data(c, 's')).message.c_str());
  for (const char* bad : {"", "a1", "a1:", "a1:abcdefg", "z1:abcdefgh", "a0:abcdefgh", "a1:abcdefgh", "a99999999999:abcdefgh", "a-1:abcdefgh"}) {
    const plain::AskTap t = d.tap(bad);
    TEST_ASSERT_TRUE_MESSAGE(t.strip && t.edit.empty() && !t.toast.empty(), bad);
  }
  TEST_ASSERT_TRUE(h.ran.empty());
  h.works = false;   // the store refused: the card and its buttons stay
  plain::AskTap t = d.tap(data(c, 'a'));
  TEST_ASSERT_TRUE(!t.strip && t.edit.empty());
  TEST_ASSERT_EQUAL_STRING("Couldn't store that.", t.message.c_str());
  h.works = true;
  TEST_ASSERT_EQUAL_STRING("Declined.", d.tap(data(c, 'd')).toast.c_str());
  t = d.tap(data(c, 'a'));   // the second tap
  TEST_ASSERT_TRUE(t.strip);
  TEST_ASSERT_EQUAL_STRING("Number 1 was already declined at 14:03.", t.toast.c_str());
  TEST_ASSERT_EQUAL(1, h.ran.size());
  TEST_ASSERT_EQUAL_STRING("no a skill brew", h.ran[0].c_str());
}

static void test_run_this_and_drop_the_earlier_one() {
  Host h;
  plain::AskDesk d(h);
  h.put(AskKind::Call, "c1", "first");
  (void)send(d);
  h.put(AskKind::Call, "c2", "second");
  h.things[1].buttons = nimbus::net::kTgRun | nimbus::net::kTgInstead;
  h.things[1].earlier = "c1";
  const plain::AskCard c = send(d)[0];
  const plain::AskTap t = d.tap(data(c, 'i'));
  TEST_ASSERT_TRUE(t.edit.find("Approved 14:03. Done.") != std::string::npos);
  TEST_ASSERT_EQUAL(2, h.ran.size());
  TEST_ASSERT_EQUAL_STRING("yes an action c2", h.ran[0].c_str());
  TEST_ASSERT_EQUAL_STRING("no an action c1", h.ran[1].c_str());
  TEST_ASSERT_TRUE(t.edit.find("Number 1 was declined.") != std::string::npos);

  // The newer one did not go out: the earlier one waits on, nothing of his is lost.
  h.put(AskKind::Call, "c3", "third");
  (void)send(d);
  h.put(AskKind::Call, "c4", "fourth");
  h.things[1].buttons = nimbus::net::kTgRun | nimbus::net::kTgInstead;
  h.things[1].earlier = "c3";
  const plain::AskCard four = send(d)[0];
  h.works = false;
  (void)d.tap(data(four, 'i'));
  TEST_ASSERT_EQUAL(2, h.ran.size());
  TEST_ASSERT_EQUAL(2, h.things.size());
}

static void test_a_store_that_cannot_be_read_closes_nothing() {
  Host h;
  plain::AskDesk d(h);
  h.put(kSkill, "brew", "v1");
  (void)send(d);
  h.unreadable = 1u << unsigned(kSkill);
  d.scan();
  TEST_ASSERT_TRUE(d.entries().front().state == AskState::Open);
  h.unreadable = 0;
  h.things.clear();   // answered on the page
  TEST_ASSERT_EQUAL_STRING("Number 1 isn't waiting any more.", d.answer(nullptr, "1", true).c_str());
}

static void test_the_table_is_bounded() {
  Host h;
  plain::AskDesk d(h);
  for (int i = 0; i < 60; ++i) h.put(kSkill, "s" + std::to_string(i), "x");
  (void)send(d);
  TEST_ASSERT_EQUAL(plain::AskDesk::kMax - plain::AskDesk::kForCalls, d.entries().size());
  // An action was promised to the assistant and waits nowhere else: each of its eight gets a card.
  for (int i = 0; i < 8; ++i) h.put(AskKind::Call, "c" + std::to_string(i), "x");
  TEST_ASSERT_EQUAL(8, send(d).size());
  TEST_ASSERT_EQUAL(plain::AskDesk::kMax, d.entries().size());
  TEST_ASSERT_EQUAL_STRING("Done.", d.answer(nullptr, "32", true).c_str());
  TEST_ASSERT_EQUAL(41, send(d)[0].n);   // the next one had waited for room
  TEST_ASSERT_EQUAL(plain::AskDesk::kMax, d.entries().size());
}

// A whole list is one write, and its numbers are known as shown.
static void test_a_list_is_written_once() {
  Host h;
  plain::AskDesk d(h);
  d.load("", false);
  for (int i = 0; i < 20; ++i) h.put(kSkill, "s" + std::to_string(i), "x");
  d.scan();
  const int writes = h.writes;
  for (int i = 0; i < 20; ++i) TEST_ASSERT_TRUE(d.listed(kSkill, "s" + std::to_string(i)) != 0);
  d.scan();
  TEST_ASSERT_EQUAL(writes + 1, h.writes);
  plain::AskDesk after(h);
  after.load(h.file, true);
  TEST_ASSERT_EQUAL_STRING("Done.", after.answer(&kSkill, "s7", true).c_str());
}

static void test_the_keyboard() {
  TgButtons b{};
  TEST_ASSERT_EQUAL_STRING("", nimbus::net::tgKeyboardJson(b).c_str());
  b.n = 4294967295u, b.set = nimbus::net::kTgRun | nimbus::net::kTgShow;
  std::snprintf(b.tag, sizeof b.tag, "abcdefgh");
  TEST_ASSERT_EQUAL_STRING(
      "{\"inline_keyboard\":[[{\"text\":\"Approve\",\"callback_data\":\"a4294967295:abcdefgh\"},{\"text\":\"Decline\","
      "\"callback_data\":\"d4294967295:abcdefgh\"}],[{\"text\":\"Show\",\"callback_data\":\"s4294967295:abcdefgh\"}]]}",
      nimbus::net::tgKeyboardJson(b).c_str());
  nimbus::net::TgTapData t;
  TEST_ASSERT_TRUE(nimbus::net::parseTgTapData("a4294967295:abcdefgh", t));
  TEST_ASSERT_EQUAL_UINT32(4294967295u, t.n);
}

static void test_a_line_of_a_card() {
  TEST_ASSERT_EQUAL_STRING("a b c", plain::askLine("  a\n\tb \xE2\x80\xAE\xE2\x80\x8B" "c\x01 ", 40).c_str());
  TEST_ASSERT_EQUAL_STRING("gr\xC3\xBC...", plain::askLine("gr\xC3\xBC\xC3\x9F" "ezzz", 8).c_str());
}

// ---- taps, whole: who may tap, and what goes back to Telegram ----------------------------------------------------
struct Wire : plain::TapIo {
  std::vector<std::string> log;
  bool edits = true, sends = true;
  bool owner(const std::string& chat) override { return chat == "42"; }
  void answer(const std::string& id, const std::string& toast) override { log.push_back("answer " + id + " " + toast); }
  bool edit(const std::string& chat, int64_t m, const std::string& t) override {
    if (edits) log.push_back("edit " + chat + "/" + std::to_string(m) + " " + t);
    return edits;
  }
  void strip(const std::string& chat, int64_t m) override { log.push_back("strip " + chat + "/" + std::to_string(m)); }
  bool send(const std::string& chat, const std::string& t) override {
    if (sends) log.push_back("send " + chat + " " + t);
    return sends;
  }
};
static nimbus::tg::Tap tapBy(const char* from, const char* chat, bool priv, const std::string& data) {
  nimbus::tg::Tap t;
  t.id = "9", t.fromId = from, t.chatId = chat, t.inPrivate = priv, t.messageId = 7, t.data = data;
  return t;
}

static void test_only_the_owner_in_his_own_chat_taps() {
  Host h;
  plain::AskDesk d(h);
  h.put(kSkill, "brew", "v1");
  const std::string yes = data(send(d)[0], 'a');
  Wire w;
  plain::TapCrowd crowd;
  serveTap(d, tapBy("43", "42", true, yes), w, crowd, 600);     // another person
  serveTap(d, tapBy("42", "-100", false, yes), w, crowd, 600);   // the owner, in a group
  serveTap(d, tapBy("42", "42", false, yes), w, crowd, 600);    // not said to be private
  for (int i = 0; i < 500; ++i) serveTap(d, tapBy("43", "43", true, yes), w, crowd, 600);   // a member; a flood
  TEST_ASSERT_TRUE(h.ran.empty());
  TEST_ASSERT_EQUAL_MESSAGE(3, w.log.size(), "a crowd is answered three times a minute at most");
  TEST_ASSERT_EQUAL_STRING("answer 9 Only the owner can answer this.", w.log[0].c_str());
  const int writes = h.writes;
  w.log.clear();
  serveTap(d, tapBy("42", "42", true, yes), w, crowd, 600);
  TEST_ASSERT_EQUAL(2, w.log.size());
  TEST_ASSERT_EQUAL_STRING("answer 9 Approved.", w.log[0].c_str());
  TEST_ASSERT_EQUAL_STRING("edit 42/7 The assistant wants brew.\n\nApproved 14:03.", w.log[1].c_str());
  TEST_ASSERT_EQUAL(writes + 1, h.writes);
  for (int i = 0; i < 100; ++i) serveTap(d, tapBy("42", "42", true, yes), w, crowd, 600);   // his own flood
  TEST_ASSERT_EQUAL(1, h.ran.size());
  TEST_ASSERT_EQUAL_MESSAGE(writes + 1, h.writes, "a dead button writes nothing");
  TEST_ASSERT_EQUAL_STRING("strip 42/7", w.log.back().c_str());
}

static void test_an_action_is_answered_before_it_runs() {
  Host h;
  plain::AskDesk d(h);
  h.put(AskKind::Call, "c1", "x");
  const plain::AskCard c = send(d)[0];
  Wire w;
  w.edits = false;   // the message is too old to change: what happened is told all the same
  plain::TapCrowd crowd;
  serveTap(d, tapBy("42", "42", true, data(c, 'a')), w, crowd, 600);
  TEST_ASSERT_EQUAL(2, w.log.size());
  TEST_ASSERT_EQUAL_STRING("answer 9 Running it now.", w.log[0].c_str());
  TEST_ASSERT_EQUAL_STRING("send 42 The assistant wants c1.\n\nApproved 14:03. Done.", w.log[1].c_str());
}

// A card older than six hours: nothing ran, so nothing says it does, and the reason is a message that stays.
static void test_a_tap_on_an_action_that_ended() {
  Host h;
  plain::AskDesk d(h);
  h.put(AskKind::Call, "c1", "x");
  const plain::AskCard c = send(d)[0];
  h.things.clear();   // its time was over, and nothing looked since
  Wire w;
  plain::TapCrowd crowd;
  serveTap(d, tapBy("42", "42", true, data(c, 'a')), w, crowd, 600);
  const char* why = "Number 1 isn't waiting any more: an action waits for six hours. Nothing was sent. Ask the assistant again if you still want it.";
  TEST_ASSERT_EQUAL(3, w.log.size());
  TEST_ASSERT_EQUAL_STRING((std::string("send 42 ") + why).c_str(), w.log[0].c_str());
  TEST_ASSERT_EQUAL_STRING((std::string("answer 9 ") + why).c_str(), w.log[1].c_str());
  TEST_ASSERT_EQUAL_STRING("strip 42/7", w.log[2].c_str());
  // And one that was there, and did not go out after "Running it now": a message says why.
  h.put(AskKind::Call, "c2", "y");
  const plain::AskCard two = send(d)[0];
  h.works = false, w.log.clear();
  serveTap(d, tapBy("42", "42", true, data(two, 'a')), w, crowd, 600);
  TEST_ASSERT_EQUAL(2, w.log.size());
  TEST_ASSERT_EQUAL_STRING("answer 9 Running it now.", w.log[0].c_str());
  TEST_ASSERT_EQUAL_STRING("send 42 Couldn't store that.", w.log[1].c_str());
}

// A restart while an action was running: it waits no more, and neither answer may say that nothing was sent (v6.6.0, MUST 1).
static void test_an_action_a_restart_cut_is_not_said_to_be_unsent() {
  for (const bool sent : {true, false}) {
    Host h;
    plain::AskDesk d(h);
    h.put(AskKind::Call, "c1", "pay");
    const auto cards = send(d);
    h.things.clear();
    h.sent = sent;
    plain::AskDesk again(h);
    again.load(h.file, true);
    const std::string typed = again.answer(nullptr, "1", true), tapped = again.tap(data(cards[0], 'a')).toast;
    h.sent = false;   // its place was taken by another call since: what was known of it stays
    plain::AskDesk third(h);
    third.load(h.file, true);
    for (const std::string& line : {typed, tapped, third.answer(nullptr, "1", true)}) {
      TEST_ASSERT_EQUAL_MESSAGE(sent, line.find("may have gone through") != std::string::npos, line.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(!sent, line.find("Nothing was sent") != std::string::npos, line.c_str());
    }
    TEST_ASSERT_TRUE(h.ran.empty());
  }
}

static void test_show_says_when_it_could_not_be_sent() {
  Host h;
  plain::AskDesk d(h);
  h.put(kSkill, "brew", "v1");
  const plain::AskCard c = send(d)[0];
  Wire w;
  plain::TapCrowd crowd;
  serveTap(d, tapBy("42", "42", true, data(c, 's')), w, crowd, 600);
  TEST_ASSERT_EQUAL_STRING("send 42 the whole text of brew", w.log[0].c_str());
  TEST_ASSERT_EQUAL_STRING("answer 9 ", w.log[1].c_str());
  w.sends = false;
  serveTap(d, tapBy("42", "42", true, data(c, 's')), w, crowd, 600);
  TEST_ASSERT_EQUAL_STRING("answer 9 It couldn't be sent here. Read it on the web page.", w.log[2].c_str());
}

// Too long for one message: nothing runs before all of it reached him, by tap or typed.
static void test_what_is_too_long_is_read_first() {
  Host h;
  plain::AskDesk d(h);
  h.put(AskKind::Call, "c1", "x");
  h.things[0].buttons = nimbus::net::kTgRun;
  h.things[0].partly = true;
  const plain::AskCard c = send(d)[0];
  const std::string kb = nimbus::net::tgKeyboardJson(c.buttons);
  TEST_ASSERT_TRUE(kb.find("Approve") == std::string::npos && kb.find("Show") != std::string::npos && kb.find("Decline") != std::string::npos);
  Wire w;
  plain::TapCrowd crowd;
  serveTap(d, tapBy("42", "42", true, data(c, 'a')), w, crowd, 600);   // a made-up yes
  TEST_ASSERT_EQUAL_STRING("answer 9 All of it follows.", w.log.back().c_str());
  plain::AskCard whole;
  TEST_ASSERT_TRUE(d.next(whole) && whole.asked);
  TEST_ASSERT_TRUE(whole.text.find("the whole text of c1") == 0 && (whole.buttons.set & nimbus::net::kTgRun));
  // It did not get out (told() never came): whatever he sends or taps, it follows first.
  serveTap(d, tapBy("42", "42", true, data(whole, 'a')), w, crowd, 600);
  TEST_ASSERT_TRUE(d.answer(nullptr, "1", true).find("Nothing was run yet") == 0);
  TEST_ASSERT_TRUE(h.ran.empty());
  TEST_ASSERT_TRUE(d.next(whole));
  d.told(whole.n);
  TEST_ASSERT_FALSE(d.next(whole));
  plain::AskDesk again(h);   // a restart keeps it
  again.load(h.file, true);
  again.scan();
  w.log.clear();
  serveTap(again, tapBy("42", "42", true, data(whole, 'a')), w, crowd, 600);
  TEST_ASSERT_EQUAL(1, h.ran.size());
  // The buttons stand under the last part of a long text: what came of it is a message of its own, and the text stays.
  TEST_ASSERT_EQUAL_STRING("send 42 Number 1: Approved 14:03. Done.", w.log[1].c_str());
  TEST_ASSERT_EQUAL_STRING("strip 42/7", w.log[2].c_str());

  h.put(AskKind::Call, "c2", "y");
  h.things[0].partly = true;
  const plain::AskCard two = send(again)[0];
  const std::string n = std::to_string(two.n);
  TEST_ASSERT_EQUAL_STRING(("Nothing was run yet: it's too long for one message, so all of it follows. To run it, read that and send /ok " + n + " again.").c_str(),
                           again.answer(nullptr, n, true).c_str());
  TEST_ASSERT_TRUE(again.next(whole));
  again.told(whole.n);
  TEST_ASSERT_EQUAL(1, h.ran.size());
  TEST_ASSERT_EQUAL_STRING("Done.", again.answer(nullptr, n, true).c_str());
}

// Show of a text that takes more than one message (the board round of v6.6.0, step 9): he answers under the last part of it, not a
// screen or two further up. The card itself could be answered before, and still can.
static void test_what_show_sends_in_parts_ends_with_its_buttons() {
  for (const size_t size : {size_t(40), nimbus::orch::kTelegramPartBytes, nimbus::orch::kTelegramPartBytes + 1, size_t(9000)})
    for (const char answer : {'a', 'd'})
      for (const bool first : {true, false}) {   // tapped on the first card, or under the text
        const bool parts = size > nimbus::orch::kTelegramPartBytes;
        const std::string what = std::to_string(size) + " B, " + answer + (first ? ", on the card" : ", under the text");
        Host h;
        plain::AskDesk d(h);
        h.put(kSkill, "brew", "v1");
        h.things[0].buttons = nimbus::net::kTgYesNo | nimbus::net::kTgShow;
        h.whole.assign(size, 'x');
        const plain::AskCard c = send(d)[0];
        TEST_ASSERT_EQUAL_MESSAGE(nimbus::net::kTgYesNo | nimbus::net::kTgShow, c.buttons.set, what.c_str());
        Wire w;
        plain::TapCrowd crowd;
        serveTap(d, tapBy("42", "42", true, data(c, 's')), w, crowd, 600);
        plain::AskCard whole = c;
        TEST_ASSERT_EQUAL_MESSAGE(parts, d.next(whole), what.c_str());
        if (!parts) {
          TEST_ASSERT_EQUAL_STRING_MESSAGE(("send 42 " + h.whole).c_str(), w.log[0].c_str(), what.c_str());
          if (!first) continue;
        } else {
          TEST_ASSERT_EQUAL_STRING_MESSAGE("answer 9 All of it follows.", w.log.back().c_str(), what.c_str());
          TEST_ASSERT_TRUE_MESSAGE(whole.asked && whole.n == c.n && whole.text.find(h.whole) == 0, what.c_str());
          TEST_ASSERT_EQUAL_MESSAGE(nimbus::net::kTgYesNo, whole.buttons.set, what.c_str());   // no Show under what it showed
          d.told(whole.n);
          TEST_ASSERT_FALSE_MESSAGE(d.next(whole), what.c_str());
        }
        w.log.clear();
        serveTap(d, tapBy("42", "42", true, data(first ? c : whole, answer)), w, crowd, 600);
        const std::string word = answer == 'a' ? "Approved 14:03." : "Declined 14:03.";
        TEST_ASSERT_EQUAL_STRING_MESSAGE(answer == 'a' ? "yes a skill brew" : "no a skill brew", h.ran.at(0).c_str(), what.c_str());
        if (parts) {   // the text stays, and says at its end what came of it
          for (const std::string& line : {"send 42 Number 1: " + word, std::string("strip 42/7")})
            TEST_ASSERT_EQUAL_MESSAGE(1, (int)std::count(w.log.begin(), w.log.end(), line), (what + ": " + line).c_str());
        } else {
          TEST_ASSERT_EQUAL_MESSAGE(0, (int)std::count_if(w.log.begin(), w.log.end(), [](const std::string& l) { return l.find("strip") == 0; }), what.c_str());
        }
      }
}

// The same for a thing that is approved, not run; and one that no row of messages holds stops no other card.
static void test_what_is_cut_is_read_before_it_is_approved() {
  Host h;
  plain::AskDesk d(h);
  h.put(kSkill, "brew", "v1");
  h.things[0].partly = true;
  TEST_ASSERT_EQUAL(1, send(d).size());
  const std::string line = d.answer(&kSkill, "1", true);
  TEST_ASSERT_TRUE_MESSAGE(line.find("Nothing was approved yet: it's too long") == 0, line.c_str());
  plain::AskCard whole;
  TEST_ASSERT_TRUE(d.next(whole) && whole.asked && whole.buttons.set == nimbus::net::kTgYesNo);
  d.told(whole.n);
  TEST_ASSERT_EQUAL_STRING("Done.", d.answer(&kSkill, "1", true).c_str());
  h.put(kSkill, "bake", "v1");
  h.things[0].partly = true;
  h.whole.assign(40000, 'x');
  const auto two = send(d);
  TEST_ASSERT_TRUE(d.answer(&kSkill, "2", true).find("Read it on the web page") != std::string::npos);
  TEST_ASSERT_TRUE(d.tap(data(two[0], 's')).toast.find("Read it on the web page") != std::string::npos && !d.next(whole));
  h.put(kRoutine, "lp1", "r1");
  TEST_ASSERT_EQUAL(1, send(d).size());
  TEST_ASSERT_EQUAL(1, h.ran.size());
}

// What waited before this version was told of by the earlier one: numbered for the lists, no shower of messages.
static void test_the_first_start_sends_nothing_old() {
  Host h;
  plain::AskDesk d(h);
  d.load("", false);
  h.put(kSkill, "brew", "v1");
  TEST_ASSERT_EQUAL(0, send(d).size());
  TEST_ASSERT_EQUAL(1, d.listed(kSkill, "brew"));
  h.put(kSkill, "bake", "v1");
  TEST_ASSERT_EQUAL(1, send(d).size());
}

static void test_the_answer_to_a_tap() {
  using nimbus::net::tgTapAnswer;
  TEST_ASSERT_EQUAL_STRING("callback_query_id=12&text=It%27s%20number%205%20%26%20more", tgTapAnswer("12", "It's number 5 & more").c_str());
  TEST_ASSERT_EQUAL_STRING("callback_query_id=12", tgTapAnswer("12", "").c_str());
  TEST_ASSERT_EQUAL_STRING("callback_query_id=12", tgTapAnswer("12", std::string(300, 'x')).c_str());
  TEST_ASSERT_EQUAL_STRING("", tgTapAnswer("12\r\nX: 1", "a").c_str());
}

static std::string command(plain::AskDesk& d, const char* text, bool group = false) {
  std::string reply;
  return plain::askCommand(d, nimbus::orch::parseCommand(text), group, reply) ? reply : std::string("(not ours)");
}

static void test_the_commands() {
  Host h;
  plain::AskDesk d(h);
  h.put(AskKind::Skill, "brew", "a");      // 1
  h.put(AskKind::Routine, "lp1a2b3c", "a");   // 2
  h.put(AskKind::Note, "p1", "a");         // 3
  h.put(AskKind::Server, "calendar", "a");   // 4
  h.put(AskKind::Download, "1", "a");      // 5
  h.put(AskKind::Call, "c1", "a");         // 6
  (void)send(d);
  TEST_ASSERT_EQUAL_STRING("Number 6 is an action. To answer it, send /no 6.", command(d, "/skill deny 6").c_str());
  TEST_ASSERT_EQUAL_STRING("Number 1 is a skill. To answer it, send /skill approve 1.", command(d, "/fetch approve 1").c_str());
  // What is not the desk's: the rest of each command, a name nothing waits under, a rule's own ID.
  for (const char* other : {"/skill list", "/skill show brew", "/skill approve", "/loop off lp1a2b3c", "/prefs approve p1", "/skill deny other",
                            "/prefs add approve 3", "/mcp", "/mcp approve other", "/fetch", "/help", "/clear yes"})
    TEST_ASSERT_EQUAL_STRING_MESSAGE("(not ours)", command(d, other).c_str(), other);
  for (const char* typed : {"/ok 1", "/no 1", "/skill approve 1", "/skill approve brew", "/loop deny lp1a2b3c"})   // as a tap there
    TEST_ASSERT_TRUE_MESSAGE(command(d, typed, true).find("in a group") != std::string::npos, typed);
  TEST_ASSERT_TRUE(h.ran.empty());
  for (const char* ok : {"/skill approve 1", "/loop Approve lp1a2b3c", "/prefs approve note p1", "/mcp approve 4", "/fetch deny  5", "/no 6"})
    TEST_ASSERT_EQUAL_STRING_MESSAGE("Done.", command(d, ok).c_str(), ok);
  TEST_ASSERT_EQUAL(6, h.ran.size());
  TEST_ASSERT_EQUAL_STRING("yes a note p1", h.ran[2].c_str());
  TEST_ASSERT_EQUAL_STRING("no a download 1", h.ran[4].c_str());
}

// However he writes it, a yes counts for what the card showed: the command's own code, which compares nothing, never gets it.
static void test_every_spelling_of_an_approval_is_the_desks() {
  Host h;
  plain::AskDesk d(h);
  h.put(AskKind::Skill, "tea", "v1");
  h.put(AskKind::Routine, "lp1a2b3c", "v1");
  h.put(AskKind::Note, "p1", "v1");
  h.put(AskKind::Download, "1", "v1");
  (void)send(d);
  for (const char* id : {"tea", "lp1a2b3c", "p1", "1"})
    for (auto& t : h.things)
      if (t.id == id) t.body = "v2";   // another one now, and he was not shown it
  for (const char* typed : {"/skill approve Tea", "/SKILL APPROVE TEA", "/skill approve\ttea", "/skill\tapprove\n tea", "/skill  Approve  tea ", "/loop approve LP1A2B3C",
                            "/LOOP\tAPPROVE\tlp1a2b3c", "/prefs approve\tnote p1", "/prefs approve note\tP1", "/PREFS Approve Note P1", "/fetch approve\t1", "/skill approve tea now",
                            "/skill approve other", "/loop approve lp999999"}) {
    const std::string reply = command(d, typed);
    TEST_ASSERT_TRUE_MESSAGE(reply.find("othing") != std::string::npos, (std::string(typed) + " -> " + reply).c_str());
    TEST_ASSERT_TRUE_MESSAGE(h.ran.empty(), typed);
  }
  (void)send(d);
  TEST_ASSERT_TRUE(command(d, "/skill approve TEA").find("changed since the first message") != std::string::npos);
  TEST_ASSERT_TRUE(h.ran.empty());
  h.put(AskKind::Skill, "Mint", "v1");
  (void)send(d);
  TEST_ASSERT_EQUAL_STRING("Done.", command(d, "/skill approve\tmint").c_str());
  TEST_ASSERT_EQUAL_STRING("yes a skill Mint", h.ran[0].c_str());
}

static plain::AskThing ofRoutine(const nimbus::orch::LoopRecord& l, const std::string& to = "") {
  std::vector<plain::AskThing> out;
  plain::routineAsk(l, to, out);
  return out.at(0);
}
static std::string bodyOf(const nimbus::orch::FetchReq& r) {
  std::vector<plain::AskThing> out;
  plain::downloadAsk(r, out);
  return out.at(0).body;
}

// A server whose tools changed: the card names what is new, or says that it cannot; it never stands there with an empty list.
static void test_a_server_with_other_tools() {
  std::vector<plain::AskThing> out;
  plain::serverAsk("mail", "https://mail.example.com/mcp", "{}", "", {}, out);
  plain::serverAsk("mail", "https://mail.example.com/mcp", "{}", "1a2b", {"wipe", "pay"}, out);
  plain::serverAsk("mail", "https://mail.example.com/mcp", "{}", "1a2b", {}, out);
  const auto ends = [&out](size_t i, const std::string& with) { return out[i].text.size() > with.size() && !out[i].text.compare(out[i].text.size() - with.size(), with.size(), with); };
  TEST_ASSERT_TRUE_MESSAGE(ends(0, "waits for your OK before the assistant may use it."), out[0].text.c_str());
  TEST_ASSERT_TRUE_MESSAGE(ends(1, "before every change.\nNew or changed: wipe, pay."), out[1].text.c_str());
  TEST_ASSERT_TRUE_MESSAGE(ends(2, "before every change.\nIt isn't known which tools are different."), out[2].text.c_str());
}

static void test_what_a_store_asks() {
  nimbus::orch::LoopRecord l;
  l.id = "lp1a2b3c", l.name = "News", l.prompt = "Read the news\nand tell me.", l.chatId = "42";
  l.sched.kind = nimbus::orch::SchedKind::Daily, l.sched.minuteOfDay = 480;
  const plain::AskThing a = ofRoutine(l);
  TEST_ASSERT_EQUAL_STRING("The assistant wants to run a routine, \"News\" (daily 08:00).\nIt will do this: Read the news and tell me.", a.text.c_str());
  // Another person's chat stands on the card and under Show; the longest text a routine has is not cut (v6.6.0, MUST 3).
  TEST_ASSERT_TRUE(ofRoutine(l, "Kim (777)").text.find("\nIts messages go to: Kim (777)\n") != std::string::npos);
  TEST_ASSERT_TRUE(plain::routineAskText(l, "Kim (777)").find("Kim (777)") != std::string::npos && plain::routineAskText(l, "").find("go to") == std::string::npos);
  nimbus::orch::LoopRecord longest = l;
  longest.prompt.assign(nimbus::orch::kLoopPromptMax - 4, 'x');
  longest.prompt += " end";
  const plain::AskThing whole = ofRoutine(longest);
  TEST_ASSERT_TRUE(whole.text.find(longest.prompt) != std::string::npos && !whole.partly && whole.buttons == nimbus::net::kTgYesNo);
  for (int i = 0; i < 4; ++i) {   // everything a yes puts in force stands in the body; when it ran last does not
    nimbus::orch::LoopRecord m = l;
    if (i == 0) m.name = "Newt";
    if (i == 1) m.prompt += " Then mail it.";
    if (i == 2) m.chatId = "43";
    if (i == 3) m.sched.minuteOfDay = 481;
    TEST_ASSERT_TRUE(ofRoutine(m).body != a.body);
  }
  l.nextRun = 99, l.lastRun = 98;
  TEST_ASSERT_TRUE(ofRoutine(l).body == a.body);

  nimbus::orch::FetchReq r;
  r.id = 1, r.url = "https://a.example/x", r.project = "p", r.name = "x.pdf";
  const std::string one = bodyOf(r);
  r.url = "https://b.example/x";
  TEST_ASSERT_TRUE(bodyOf(r) != one);

  std::string id;
  const nimbus::orch::Principal owner = nimbus::orch::principalForRole("owner", nimbus::orch::Role::Admin);
  TEST_ASSERT_TRUE(plain::noteAskWho("p1", owner, id).owner);
  TEST_ASSERT_TRUE(!plain::noteAskWho("77/p2", owner, id).owner && id == "p2");
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_the_commands);
  RUN_TEST(test_every_spelling_of_an_approval_is_the_desks);
  RUN_TEST(test_only_the_owner_in_his_own_chat_taps);
  RUN_TEST(test_an_action_is_answered_before_it_runs);
  RUN_TEST(test_a_tap_on_an_action_that_ended);
  RUN_TEST(test_an_action_a_restart_cut_is_not_said_to_be_unsent);
  RUN_TEST(test_show_says_when_it_could_not_be_sent);
  RUN_TEST(test_what_show_sends_in_parts_ends_with_its_buttons);
  RUN_TEST(test_what_is_too_long_is_read_first);
  RUN_TEST(test_what_is_cut_is_read_before_it_is_approved);
  RUN_TEST(test_the_first_start_sends_nothing_old);
  RUN_TEST(test_the_answer_to_a_tap);
  RUN_TEST(test_what_a_store_asks);
  RUN_TEST(test_a_server_with_other_tools);
  RUN_TEST(test_a_number_answers_and_a_name_goes_on_working);
  RUN_TEST(test_a_changed_thing_is_not_approved_by_the_old_number_name_or_button);
  RUN_TEST(test_the_message_he_asked_for_is_marked_and_goes_first);
  RUN_TEST(test_the_message_of_a_changed_thing_is_asked_for_too);
  RUN_TEST(test_another_admin_asks_for_no_message_in_the_owners_chat);
  RUN_TEST(test_another_admin_asks_for_no_whole_text_in_the_owners_chat);
  RUN_TEST(test_a_promised_message_follows_though_it_changed);
  RUN_TEST(test_a_name_nobody_was_shown_is_not_approved);
  RUN_TEST(test_a_number_is_never_used_twice_also_after_a_restart);
  RUN_TEST(test_a_lost_file_gives_no_number_twice);
  RUN_TEST(test_an_open_card_lives_over_a_restart_and_is_not_sent_again);
  RUN_TEST(test_no_number_is_shown_that_is_not_stored);
  RUN_TEST(test_a_number_of_another_kind_names_the_command);
  RUN_TEST(test_taps);
  RUN_TEST(test_run_this_and_drop_the_earlier_one);
  RUN_TEST(test_a_store_that_cannot_be_read_closes_nothing);
  RUN_TEST(test_the_table_is_bounded);
  RUN_TEST(test_a_list_is_written_once);
  RUN_TEST(test_the_keyboard);
  RUN_TEST(test_a_line_of_a_card);
  return UNITY_END();
}

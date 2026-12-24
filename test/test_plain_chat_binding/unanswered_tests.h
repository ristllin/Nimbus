// Lane E2-UNA1: a model request that went out and got no whole answer counts, at an estimate on the high side, once each: the
// spend that is filed for the turn (the Usage page, the month, the day, a provider's limit) and the figure the limits read
// inside the turn. One that never went out, or was refused, does not. Included by main.cpp.
#pragma once

namespace una1 {
using nimbus::orch::TurnSpend;
using nimbus::orch::UsageLedger;

inline uint64_t priced(const TurnSpend& s) { return UsageLedger().priceTurnMicro(s); }
inline sp::Step lost(const char* err = "no response", uint32_t takesMs = 4000) { return sp::transportCut(takesMs, err); }
// The answer began and was cut: the device's transport gives the status and no error text (transport_tls.cpp readBody).
inline sp::Step cutBody() { return sp::raw(200, R"({"id":"msg_1","type":"message","role":"assistant","content":[{"type":"text","te)"); }
inline sp::Step say(const std::string& text, uint32_t in, uint32_t read, uint32_t written, uint32_t out) {
  sp::Step s = sp::say(text);
  s.model = "claude-sonnet-5-5";   // the row the turn is filed under is the model that answered
  s.usage.input = in, s.usage.cacheRead = read, s.usage.cacheWrite = written, s.usage.output = out;
  return s;
}

// The chat with what its limits were told, and what its turns filed.
struct Chat : Device {
  std::vector<nimbus::orch::TokenUsage> told;
  std::string name;
  explicit Chat(const char* model = "claude-sonnet-5-5", bool backup = false) : name(model) {
    pendingSpend = [this](const std::string&, const std::string&, const nimbus::orch::TokenUsage& u) { told.push_back(u); };
    if (backup) fallbacks = {{"openai", "gpt-5.6-luna"}};
    moreDeps = [](plain::ChatBindingDeps& d) {
      d.viewCapacity = plain::deviceViewCapacity();
      d.monthCeilingMicro = [] { return (uint64_t)20000000; };   // the default
    };
    reg.add("calc", "Exact decimal arithmetic.", [](ArduinoJson::JsonObjectConst, const nimbus::orch::Principal&) {
      return nimbus::orch::ToolResult{true, "4", ""};
    });
    TEST_ASSERT_TRUE(boot(model).ok());
  }
  // A conversation of about 200,000 B (56,000 tokens at 3.5 B; not yet one that is summarized), every answer's prompt in the
  // cache but what is new.
  uint32_t whole = 0;
  void grow(int turns = 14) {
    for (int i = 0; i < turns; ++i) {
      ms += 20000;
      const uint32_t fresh = 4000;
      sp::Step a = una1::say(std::string(7800, 'r'), 100, whole, fresh - 100, 300);
      a.model = name;
      model.push(a);
      TEST_ASSERT_TRUE(Device::say(std::to_string(i) + " " + std::string(5800, 'q')).ok());
      whole += fresh;
    }
    TEST_ASSERT_EQUAL_MESSAGE(turns, (int)model.requests().size(), "a summary came between");
    TEST_ASSERT_TRUE_MESSAGE(model.last().body.size() > (size_t)turns * 12000, std::to_string(model.last().body.size()).c_str());
    usage.clear(), told.clear();
  }
  // What the turns since filed at one provider, in micro-USD.
  uint64_t filedAt(const std::string& provider) const {
    uint64_t sum = 0;
    for (const TurnSpend& t : usage) {
      TurnSpend one;
      for (size_t i = 0; i < t.n; ++i)
        if (provider == t.slot[i].host) one.slot[one.n++] = t.slot[i];
      sum += priced(one);
    }
    return sum;
  }
  uint64_t filed() const {
    uint64_t sum = 0;
    for (const TurnSpend& s : usage) sum += priced(s);
    return sum;
  }
  uint64_t toldMicro() const {
    TurnSpend s;
    for (const auto& u : told) s.add("anthropic", "claude-sonnet-5-5", u);
    return priced(s);
  }
};

inline void test_a_request_that_got_no_answer_is_counted() {
  uint64_t one = 0;
  for (const bool thrice : {false, true}) {   // a hang is not sent again; a broken connection is, twice
    Chat c;
    for (int i = 0; i < 3; ++i) c.model.push(thrice ? lost() : lost("no response", 600000));
    (void)c.say("What is on today?");
    TEST_ASSERT_FALSE(c.out.delivered && c.out.rounds);
    TEST_ASSERT_EQUAL(thrice ? 3 : 1, (int)c.model.requests().size());
    TEST_ASSERT_EQUAL_MESSAGE(1, (int)c.usage.size(), "the turn filed nothing");
    TEST_ASSERT_TRUE_MESSAGE(c.filed() > 0, "sent, and counted as nothing");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE((uint32_t)c.filed(), (uint32_t)c.toldMicro(), "the limits inside the turn read another figure");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE((thrice ? 3 : 1) * 740, c.usage[0].slot[0].out, "each sent request once");
    for (const sp::Recorded& r : c.model.requests())   // why the second and the third are counted as reading
      TEST_ASSERT_TRUE_MESSAGE(r.body.find("\"cache_control\"") != std::string::npos, "a chat's request marks no cache");
    if (!thrice) one = c.filed();   // (the first of three writes the cache the other two read)
    else TEST_ASSERT_TRUE(c.filed() > 2 * one && c.filed() < 3 * one);
  }
}

inline void test_a_cut_answer_is_counted_beside_the_whole_one() {
  Chat whole;
  whole.model.push(say("Nothing.", 900, 0, 0, 30));
  TEST_ASSERT_TRUE(whole.say("What is on today?").ok());
  // Cut in its headers: asked again, twice; then the whole answer.
  Chat headers;
  headers.model.push(lost("response headers cut short"));
  headers.model.push(lost("response headers cut short"));
  headers.model.push(say("Nothing.", 900, 0, 0, 30));
  TEST_ASSERT_TRUE(headers.say("What is on today?").ok());
  TEST_ASSERT_TRUE(headers.out.delivered);
  TEST_ASSERT_EQUAL(3, (int)headers.model.requests().size());
  // Cut in its body: status 200, no error text. Not asked again.
  Chat body;
  body.model.push(cutBody());
  (void)body.say("What is on today?");
  TEST_ASSERT_EQUAL(1, (int)body.model.requests().size());
  const uint64_t one = body.filed();
  TEST_ASSERT_TRUE_MESSAGE(one > 0, "a cut body counted as nothing");
  TEST_ASSERT_TRUE_MESSAGE(headers.filed() > whole.filed() + one && headers.filed() < whole.filed() + 2 * one, "two cut answers and the whole one");
  // Never as the size of a whole answer: what starts a compaction reads the answered request alone.
  TEST_ASSERT_EQUAL_UINT32(whole.out.end.lastPromptTokens, headers.out.end.lastPromptTokens);
}

// Lane E2-SML5 (list item 93): a lost request is filed at the price of its size, as the limits inside the turn count it: over
// Haiku's 100,000 tokens at its dearer row, also when a backup ends the turn. The conversation's size stays an answer's own figure.
inline void test_sml5_a_lost_long_request_is_filed_at_a_long_ones_price() {
  const std::string haiku = "claude-haiku-5-5", dear = haiku + nimbus::orch::kLongTierSuffix;
  enum { Ends, Backup, Answered };
  for (const int then : {Ends, Backup, Answered})
    for (const uint32_t first : {60000u, 99990u}) {   // a round answered just under it; the next one, a little longer, is lost
      Chat c(haiku.c_str(), then == Backup);
      sp::Step s = sp::call("calc", "{}");
      s.model = haiku, s.usage.input = first;
      c.model.push(s);
      for (int i = 0; i < (then == Answered ? 1 : 3); ++i) c.model.push(lost());
      if (then != Ends) {
        s = say("There.", 50000, 0, 0, 60);
        s.model = then == Backup ? "gpt-5.6-luna" : haiku;
        c.model.push(s);
      }
      (void)c.say("Add it up.");
      const std::string at = std::to_string(then) + " " + std::to_string(first);
      TEST_ASSERT_EQUAL_MESSAGE(then == Ends ? 4 : then == Backup ? 5 : 3, (int)c.model.requests().size(), at.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(then == Backup ? 2 : 1, (int)c.usage[0].n, at.c_str());
      TEST_ASSERT_EQUAL_STRING_MESSAGE(first > 99000 ? dear.c_str() : haiku.c_str(), c.usage[0].slot[0].model, at.c_str());
      if (then == Backup) TEST_ASSERT_EQUAL_STRING_MESSAGE("gpt-5.6-luna", c.usage[0].slot[1].model, at.c_str());
      if (then != Backup) TEST_ASSERT_TRUE_MESSAGE(c.filed() >= c.out.end.microUsd, (at + ": the limits read more than is filed").c_str());
      TEST_ASSERT_EQUAL_UINT32_MESSAGE(then == Ends ? first : 50000, c.out.end.lastPromptTokens, at.c_str());
    }
}

// What is not that long pays no such price. After a look-up the provider's figure holds what the connector gave, which the next
// request does not show; and with no answer before it (a restart) a request is counted at near twice of what it is.
inline void test_sml5_a_lost_request_is_no_long_one_by_a_guess() {
  Chat c("claude-haiku-5-5");
  sp::Step s = mct1::claude({mct1::said("Looking. "), mct1::use("mcptoolu_1", "bat"), mct1::res("mcptoolu_1", std::string(200 * 1024, 'w')), mct1::said("A cat.")});
  s.rawBody.replace(s.rawBody.find("\"input_tokens\":20,"), 18, "\"input_tokens\":150020,");
  c.model.push(s);
  TEST_ASSERT_TRUE(c.say("Read the whole wiki of bat.").ok());
  TEST_ASSERT_EQUAL_STRING("claude-haiku-5-5:long", c.usage[0].slot[0].model);
  const auto counted = [&c] {
    const auto& a = c.usage[0].slot[0];
    TEST_ASSERT_EQUAL_STRING("claude-haiku-5-5", a.model);
    return a.in + a.cacheR + a.cacheW;
  };
  c.usage.clear();
  c.model.push(lost("no response", 600000));
  (void)c.say("And now?");
  // At one token per two characters, rounded up twice: what stood at the look-up, and what is new since.
  TEST_ASSERT_TRUE_MESSAGE(counted() <= c.model.last().body.size() / 2 + 1, (std::to_string(counted()) + " tokens").c_str());

  Chat big("claude-haiku-5-5");
  big.grow();
  big.binding.reset();
  TEST_ASSERT_TRUE(big.boot("claude-haiku-5-5").ok());
  for (int i = 0; i < 3; ++i) big.model.push(lost());
  (void)big.say(std::string(30000, 'q'));
  TEST_ASSERT_EQUAL(17, (int)big.model.requests().size());
  TEST_ASSERT_TRUE_MESSAGE(big.model.last().body.size() > 200000, "a count at twice its size stays under the limit too");
  TEST_ASSERT_EQUAL_STRING("claude-haiku-5-5", big.usage[0].slot[0].model);
}

// The size of ordinary text, as measured on Claude's requests (tx/budget.h: 2.993 bytes a token).
inline uint32_t tokensIn(const std::string& body) { return (uint32_t)(body.size() * 1000 / 2993); }

// Review V1: nor does what is new since an answer: four long files read at once, and the request that brings them lost. What it
// is counted at (a token per two characters) is over the limit, what it can be is not.
inline void test_sml5_new_text_is_no_long_request_by_a_guess() {
  const auto file = [](const std::string& path) { return sp::Call{"read_file", "{\"path\":\"" + path + "\"}", ""}; };
  for (const int tries : {0, 1, 2}) {
    Chat c("claude-haiku-5-5");
    c.reg.add("read_file", "Read a file.", [](ArduinoJson::JsonObjectConst a, const nimbus::orch::Principal&) {
      return nimbus::orch::ToolResult::ok(std::string(32700, *(a["path"] | "p")));
    });
    TEST_ASSERT_TRUE(c.boot("claude-haiku-5-5").ok());
    c.grow(8);
    int asked = 0;
    c.model.respondWith([&](const sp::Recorded& r, size_t) {
      ++asked;
      if (asked > 1 && asked < 2 + tries) return lost();
      sp::Step s = asked == 1 ? sp::calls({file("a.md"), file("b.md"), file("c.md"), file("d.md")}) : sp::say("Compared.");
      s.model = "claude-haiku-5-5", s.usage.input = tokensIn(r.body), s.usage.output = 60;
      return s;
    });
    TEST_ASSERT_TRUE(c.say("Compare the four files.").ok());
    TEST_ASSERT_EQUAL(2 + tries, asked);
    const size_t body = c.model.last().body.size();
    TEST_ASSERT_TRUE_MESSAGE(body > 235000 && tokensIn(c.model.last().body) < 90000, std::to_string(body).c_str());
    TEST_ASSERT_EQUAL_STRING("claude-haiku-5-5", c.usage[0].slot[0].model);
  }
}

// Review V2: what a lost request is counted at after a look-up is never under what it is, though what the connector gave is taken
// out of it, all but so much of it as the body could be; and in a long conversation that count makes it no long request.
inline void test_sml5_a_lost_request_after_a_look_up_is_not_counted_low() {
  for (const char* model : {"claude-sonnet-5-5", "claude-haiku-5-5"})
    for (const uint32_t gave : {60u, 40000u}) {
      Chat c(model);
      c.grow();
      sp::Step s = mct1::claude({mct1::said("Looking. "), mct1::use("mcptoolu_1", "bat"), mct1::res("mcptoolu_1", "A bat."), mct1::said("A cat.")});
      const std::string named = "claude-haiku-5-5";
      s.rawBody.replace(s.rawBody.find(named), named.size(), model);
      const std::string q(20000, 'q');
      c.model.respondWith([&](const sp::Recorded& r, size_t) {
        sp::Step a = s;
        a.rawBody.replace(a.rawBody.find("\"input_tokens\":20,"), 18, "\"input_tokens\":" + std::to_string(tokensIn(r.body) + gave) + ",");
        return a;
      });
      TEST_ASSERT_TRUE(c.say(q).ok());
      c.usage.clear(), c.ms += 600000;
      c.model.respondWith([](const sp::Recorded&, size_t) { return lost(); });
      (void)c.say("And now?");
      const auto& a = c.usage[0].slot[0];
      const std::string& body = c.model.last().body;
      const uint32_t counted = a.in + a.cacheR + a.cacheW;
      const std::string what = std::string(a.model) + " " + std::to_string(counted / 3) + " tokens after " + std::to_string(gave) + ", the body " + std::to_string(body.size());
      TEST_ASSERT_TRUE_MESSAGE(body.size() > 200000, what.c_str());
      TEST_ASSERT_TRUE_MESSAGE(counted >= 3 * tokensIn(body), what.c_str());
      TEST_ASSERT_TRUE_MESSAGE(counted <= 3 * (body.size() / 2 + 1), what.c_str());
      TEST_ASSERT_EQUAL_STRING_MESSAGE(model, a.model, what.c_str());
    }
}

// Review V4: a turn's longest request decides its row wherever it stands in it, as the limits inside the turn count it: a shorter
// one can follow it (photos taken out). A head's own only: not the one another head answered before it.
inline void test_sml5_a_long_request_before_a_shorter_one_is_filed_as_long() {
  const std::string haiku = "claude-haiku-5-5";
  Chat c(haiku.c_str());
  for (const uint32_t in : {120000u, 50000u}) {
    sp::Step s = in > 100000 ? sp::call("calc", "{}") : sp::say("There.");
    s.model = haiku, s.usage.input = in;
    c.model.push(s);
  }
  TEST_ASSERT_TRUE(c.say("Add it up.").ok());
  TEST_ASSERT_EQUAL_STRING((haiku + nimbus::orch::kLongTierSuffix).c_str(), c.usage[0].slot[0].model);
  TEST_ASSERT_TRUE(c.filed() >= c.out.end.microUsd);
  TEST_ASSERT_EQUAL_UINT32(50000, c.out.end.lastPromptTokens);

  Chat two;
  two.provider = "openai", two.fallbacks = {{"anthropic", haiku}};
  TEST_ASSERT_TRUE(two.boot("gpt-5.6-luna").ok());
  sp::Step s = sp::call("calc", "{}");
  s.model = "gpt-5.6-luna", s.usage.input = 150000;
  two.model.push(s);
  for (int i = 0; i < 6; ++i) two.model.push(lost());
  (void)two.say("Add it up.");
  TEST_ASSERT_EQUAL(2, (int)two.usage[0].n);
  TEST_ASSERT_EQUAL_STRING(haiku.c_str(), two.usage[0].slot[1].model);
}

inline void test_an_answer_that_reports_no_usage_is_filed_too() {
  Chat c;
  sp::Step s = say("Nothing.", 0, 0, 0, 0);
  c.model.push(s);
  TEST_ASSERT_TRUE(c.say("What is on today?").ok());
  TEST_ASSERT_TRUE_MESSAGE(c.filed() > 0, "the turn's own guard counts it and the ledger does not");
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(c.out.end.microUsd, (uint32_t)c.filed(), "the guard and the ledger count two figures");
  TEST_ASSERT_EQUAL_UINT32((uint32_t)c.filed(), (uint32_t)c.toldMicro());
}

// Nothing was billed: it never went out (no connection, a write that failed, the spend gate's own refusal) or was refused.
inline void test_what_never_went_out_or_was_refused_is_not_counted() {
  const sp::Step steps[] = {lost("connect failed"), lost("head write failed"), lost("tls work-slot busy"),
                            lost("body truncated: write failed after 0 of 900 bytes"), lost(nimbus::orch::kSpendFrozenError),
                            sp::httpError(500), sp::httpError(529), sp::httpError(429), sp::httpError(400)};
  for (const sp::Step& s : steps) {
    Chat c;
    for (int i = 0; i < 3; ++i) c.model.push(s);
    (void)c.say("What is on today?");
    TEST_ASSERT_TRUE(c.model.requests().size() >= 1);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, (uint32_t)c.filed(), s.transportCut ? s.transportErr.c_str() : "a refusal");
    TEST_ASSERT_EQUAL(0, (int)c.told.size());
  }
}

// The estimate reads the conversation's own last answer: what that read and wrote is priced as read again while the cache
// lives, a long answer counts as long; after the cache's five minutes the conversation counts whole, once.
inline void test_what_the_last_answer_cached_is_priced_as_cache() {
  for (const uint32_t minutes : {1u, 20u}) {
    Chat c;
    c.model.push(say("A long answer.", 500, 95000, 4500, 900));
    TEST_ASSERT_TRUE(c.say("What is on today?").ok());
    c.told.clear();
    c.ms += minutes * 60000;
    for (int i = 0; i < 3; ++i) c.model.push(lost());
    (void)c.say("And tomorrow?");
    TEST_ASSERT_EQUAL(1, (int)c.told.size());
    const nimbus::orch::TokenUsage& u = c.told[0];
    const uint32_t cached = minutes < 5 ? 99500 : 0;
    // What is not cached is written once (the answer's own 500 uncached tokens and what was said since); then all of it is read.
    TEST_ASSERT_TRUE_MESSAGE(u.cacheWriteTokens > 100000 - cached && u.cacheWriteTokens < 100300 - cached, std::to_string(u.cacheWriteTokens).c_str());
    TEST_ASSERT_EQUAL_UINT32(cached + 2 * (cached + u.cacheWriteTokens), u.cacheReadTokens);
    TEST_ASSERT_EQUAL_UINT32(0, u.promptTokens);
    TEST_ASSERT_EQUAL_UINT32(3 * 900, u.completionTokens);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, c.out.end.lastPromptTokens, "nothing was answered");
  }
}

// A link that is dead for the day, in a conversation of 100,000 tokens, against a daily cap of 1.00 USD: the cap ends it, and
// not after a message or two.
inline void test_a_dead_link_ends_at_the_daily_cap_and_not_at_once() {
  Chat c;
  c.model.push(say("Good morning.", 500, 95000, 4500, 300));
  TEST_ASSERT_TRUE(c.say("Good morning").ok());
  c.model.respondWith([](const sp::Recorded&, size_t) { return lost(); });
  int messages = 0;
  while (c.filed() < 1000000 && messages < 60) {
    c.ms += 60000;
    (void)c.say("Are you there?");
    ++messages;
  }
  char msg[80];
  std::snprintf(msg, sizeof msg, "%d messages, %u micro-USD", messages, (unsigned)c.filed());
  TEST_ASSERT_TRUE_MESSAGE(messages < 60, "nobody counted them");
  TEST_ASSERT_TRUE_MESSAGE(messages >= 6, msg);
}

// The main model loses every answer and the backup answers, ten messages, one a minute: the main model's conversation counts
// as cached all the while (30 requests that read it, about 0.40 USD), not whole in each message.
inline void test_a_backup_that_answers_leaves_the_main_models_figures() {
  Chat c("claude-sonnet-5-5", true);
  c.grow();
  c.model.respondWith([&c](const sp::Recorded& r, size_t) {
    if (r.req.host == "api.anthropic.com") return lost();
    sp::Step s = say("From the backup.", 1000, c.whole, 0, 60);
    s.model = "gpt-5.6-luna";
    return s;
  });
  uint64_t before = 0;
  for (int i = 0; i < 10; ++i) {
    c.ms += 60000;
    TEST_ASSERT_TRUE(c.Device::say("Message " + std::to_string(i)).ok());
    TEST_ASSERT_TRUE(c.out.delivered);
    const uint64_t now = c.filedAt("anthropic");
    TEST_ASSERT_TRUE_MESSAGE(now - before > 30 * (uint64_t)c.whole / 100, "not counted");                 // three reads
    TEST_ASSERT_TRUE_MESSAGE(now - before < 70000, (std::to_string(i) + ": " + std::to_string(now - before)).c_str());
    before = now;
  }
  if (std::getenv("UNA_FIGURES")) std::printf("UNA ten messages with a backup: main model %llu, backup %llu micro-USD\n", (unsigned long long)before, (unsigned long long)c.filedAt("openai"));
}

// Photos sent as bytes in a message whose every try is lost: they are new once. The messages after it, with the same photos in
// view, count as reading them.
struct Photos {
  std::string pixels = std::string(60000, '\x55');
  nimbus::orch::TurnImages set;
  std::string text;
  explicit Photos(int n) {
    for (int i = 0; i < n; ++i) {
      nimbus::orch::TurnImage img;
      char ref[20];
      std::snprintf(ref, sizeof ref, "%016x", 0xab00 + i);
      img.ref = ref;
      img.mime = "image/jpeg";
      img.bytes = reinterpret_cast<const uint8_t*>(pixels.data());
      img.len = pixels.size();
      img.k = i + 1, img.n = n;
      img.tag = "[image " + std::to_string(i + 1) + "/" + std::to_string(n) + " ref=" + ref + "]";
      text += img.tag + " ";
      set.items.push_back(img);
    }
    text += "look";
  }
};
inline void test_photos_of_a_lost_request_are_new_once() {
  for (const int n : {1, 10})
    for (const bool warm : {true, false}) {
      Photos p(n);
      Chat c;
      c.grow();
      c.ms += warm ? 60000 : 20 * 60000;
      c.model.respondWith([](const sp::Recorded&, size_t) { return lost(); });
      c.photos = &p.set;
      (void)c.Device::say(p.text);
      TEST_ASSERT_EQUAL_MESSAGE(n, (int)count(c.model.last().body, "\"media_type\":\"image/jpeg\""), "the photos did not go as bytes");
      c.photos = nullptr, c.stored = &p.set;
      const uint64_t album = c.filed();
      // The conversation written once at the most, the photos once (3,000 tokens each), then read; an answer of 740 a try.
      const uint64_t most = (uint64_t)(warm ? 3 : 2) * 8000 + (warm ? 0 : 160000) + (uint64_t)n * 3000 * 5 / 2 + 60000;
      const std::string what = std::to_string(n) + (warm ? " warm: " : " cold: ") + std::to_string(album) + " of at most " + std::to_string(most);
      TEST_ASSERT_TRUE_MESSAGE(album <= most && album > (uint64_t)n * 1600 * 5 / 2, what.c_str());
      uint64_t after[3];
      for (uint64_t& a : after) {
        const uint64_t was = c.filed();
        c.ms += 60000;
        (void)c.Device::say("Are you there?");
        a = c.filed() - was;
        TEST_ASSERT_TRUE_MESSAGE(a < 80000, (what + ", then " + std::to_string(a)).c_str());
      }
      if (std::getenv("UNA_FIGURES")) std::printf("UNA %d photos, %s: the message %llu, the next ones %llu %llu %llu micro-USD\n", n, warm ? "warm" : "cold",
                                                  (unsigned long long)album, (unsigned long long)after[0], (unsigned long long)after[1], (unsigned long long)after[2]);
    }
}

// An album on Opus, two lost tries, then the answer calls a tool, under the default monthly ceiling: the turn's own spend guard
// (1.00 USD there) has no reason to stop it.
inline void test_an_album_on_a_bad_link_does_not_trip_the_spend_guard() {
  for (const int tries : {0, 2}) {
    Photos p(10);
    Chat c("claude-opus-5-5");
    c.grow();
    c.ms += 60000;
    for (int i = 0; i < tries; ++i) c.model.push(lost());
    sp::Step tool = sp::call("calc", R"({"expression":"2+2"})");
    tool.model = "claude-opus-5-5";
    tool.usage.input = 100, tool.usage.cacheRead = c.whole, tool.usage.cacheWrite = 16000, tool.usage.output = 200;
    c.model.push(tool);
    sp::Step end = say("Ten photos.", 100, c.whole + 16000, 300, 100);
    end.model = "claude-opus-5-5";
    c.model.push(end);
    c.photos = &p.set;
    const plain::Status st = c.Device::say(p.text);
    TEST_ASSERT_TRUE_MESSAGE(st.ok(), st.where);
    c.photos = nullptr;
    TEST_ASSERT_TRUE_MESSAGE(c.out.trip == plain::GuardTrip::None, std::to_string(c.out.end.microUsd).c_str());
    TEST_ASSERT_TRUE_MESSAGE(c.out.delivered, (std::to_string(tries) + " lost, requests " + std::to_string(c.model.requests().size()) + ", " + c.out.end.cause + ": " + (c.sent.empty() ? "" : c.sent.back())).c_str());
    TEST_ASSERT_TRUE_MESSAGE(c.out.end.microUsd < 500000, std::to_string(c.out.end.microUsd).c_str());
    if (std::getenv("UNA_FIGURES")) std::printf("UNA an album on opus, %d lost tries: %u micro-USD\n", tries, (unsigned)c.out.end.microUsd);
  }
}

// Lane E2-UNA2 (Z5): one lost try in a conversation whose cache is gone, then the answer writes that cache itself: the lost one
// had written nothing, so the conversation counts whole once and not twice. On the dearest model the turn goes on past its first
// tool call. `restart`: the first message after one, where nothing is known of the conversation.
struct Cold {
  Chat c{"claude-fable-5-2"};
  explicit Cold(bool restart, bool hour = false, bool connector = false) {
    if (connector) {   // one of the owner's, with a watch of its own
      plain::connectorWatch = plain::ConnectorWatch();
      c.connectors = [] { return std::vector<nimbus::orch::ConnectorInfo>{con1::server("notes", "anthropic")}; };
      TEST_ASSERT_TRUE(c.boot(c.name).ok());
    }
    if (hour) {   // the owner's one-hour cache, from the conversation's start
      c.moreDeps = [](plain::ChatBindingDeps& d) {
        d.monthCeilingMicro = [] { return (uint64_t)20000000; };
        d.e2Settings = [] {
          nimbus::orch::tx::EngineSettings s;
          s.cacheMin = 60;
          return s;
        };
      };
      TEST_ASSERT_TRUE(c.boot(c.name).ok());
    }
    c.grow();
    c.ms += (hour ? 70 : 20) * 60000;
    if (restart) TEST_ASSERT_TRUE(c.boot(c.name).ok());
  }
  sp::Step step(sp::Step s, uint32_t read, uint32_t written) {
    s.model = c.name;
    s.usage.input = 100, s.usage.cacheRead = read, s.usage.cacheWrite = written, s.usage.output = 200;
    return s;
  }
  // `wrote`: what the answer after the lost tries wrote to the cache; the rest of the conversation it read.
  uint32_t turn(int lostTries, uint32_t wrote) {
    for (int i = 0; i < lostTries; ++i) c.model.push(lost());
    c.model.push(step(sp::call("calc", R"({"expression":"2+2"})"), c.whole - std::min(c.whole, wrote), wrote));
    c.model.push(step(sp::say("Four."), c.whole, 300));
    TEST_ASSERT_TRUE(c.Device::say("What is two and two?").ok());
    return c.out.end.microUsd;
  }
};
inline void test_a_lost_try_before_an_answer_that_writes_the_cache_is_no_second_write() {
  for (const bool restart : {false, true})
    for (const bool hour : {false, true}) {
      Cold good(restart, hour);
      const uint32_t whole = good.c.whole, plainTurn = good.turn(0, whole);
      TEST_ASSERT_TRUE(good.c.out.delivered);
      for (const int tries : {1, 2}) {
        Cold bad(restart, hour);
        const uint32_t cost = bad.turn(tries, whole);
        const std::string what = std::string(restart ? "after a restart, " : "cold, ") + (hour ? "an hour, " : "") + std::to_string(tries) + " lost: " +
                                 std::to_string(cost) + " against " + std::to_string(plainTurn);
        TEST_ASSERT_TRUE_MESSAGE(bad.c.out.trip == plain::GuardTrip::None && bad.c.out.delivered, what.c_str());
        TEST_ASSERT_TRUE_MESSAGE(cost > plainTurn && cost < plainTurn + (uint32_t)tries * 100000, what.c_str());
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(cost, (uint32_t)bad.c.filed(), "the guard and the ledger count two figures");
      }
    }
}
// Review U1: the same request again is refused, and the round is asked anew without the connector, in an exchange of its own. The
// provider would have refused the lost one too, so it wrote nothing: the turn costs what it costs without the refusal.
inline void test_a_lost_try_before_a_refused_one_is_no_second_write() {
  for (const bool restart : {false, true})
    for (const int tries : {1, 2}) {
      Cold plainOne(restart, false, true);
      const uint32_t whole = plainOne.c.whole, without = plainOne.turn(tries, whole);
      Cold refused(restart, false, true);
      const size_t before = refused.c.model.requests().size();
      for (int i = 0; i < tries; ++i) refused.c.model.push(lost());
      refused.c.model.push(sp::httpError(400, R"({"type":"error","error":{"type":"invalid_request_error","message":"no"}})"));
      const uint32_t cost = refused.turn(0, whole);
      const std::string what = std::string(restart ? "after a restart, " : "cold, ") + std::to_string(tries) + " lost: " +
                               std::to_string(cost) + " against " + std::to_string(without);
      TEST_ASSERT_EQUAL_MESSAGE(tries + 3, (int)(refused.c.model.requests().size() - before), what.c_str());
      TEST_ASSERT_TRUE_MESSAGE(refused.c.out.trip == plain::GuardTrip::None && refused.c.out.delivered, what.c_str());
      TEST_ASSERT_TRUE_MESSAGE(cost <= without, what.c_str());
      TEST_ASSERT_EQUAL_UINT32_MESSAGE(cost, (uint32_t)refused.c.filed(), "the guard and the ledger count two figures");
      plain::connectorWatch = plain::ConnectorWatch();
    }
}
// Review U3: another chat kept the shared start warm, so the answer writes only a part (here a fifth) itself. A lost try that ran
// would have written that part too: it had written nothing.
inline void test_a_lost_try_before_an_answer_that_writes_a_part_is_no_write() {
  for (const bool hour : {false, true}) {
    Cold good(false, hour), bad(false, hour);
    const uint32_t part = good.c.whole / 5, plainTurn = good.turn(0, part), cost = bad.turn(1, part);
    const std::string what = std::string(hour ? "an hour: " : "") + std::to_string(cost) + " against " + std::to_string(plainTurn);
    TEST_ASSERT_TRUE_MESSAGE(cost > plainTurn && cost < plainTurn + 100000, what.c_str());
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(cost, (uint32_t)bad.c.filed(), "the guard and the ledger count two figures");
  }
}
// The other way round: the answer reads the conversation, so the lost try did write it. It stays counted as the write it was.
inline void test_a_lost_try_whose_cache_the_answer_reads_keeps_its_write() {
  Cold bad(false);
  const uint32_t whole = bad.c.whole, cost = bad.turn(1, 300);
  TEST_ASSERT_TRUE_MESSAGE(cost > whole * 10, std::to_string(cost).c_str());   // 10 USD a million written
}

inline void run() {
  RUN_TEST(test_a_lost_try_before_an_answer_that_writes_the_cache_is_no_second_write);
  RUN_TEST(test_a_lost_try_before_a_refused_one_is_no_second_write);
  RUN_TEST(test_a_lost_try_before_an_answer_that_writes_a_part_is_no_write);
  RUN_TEST(test_a_lost_try_whose_cache_the_answer_reads_keeps_its_write);
  RUN_TEST(test_a_backup_that_answers_leaves_the_main_models_figures);
  RUN_TEST(test_photos_of_a_lost_request_are_new_once);
  RUN_TEST(test_an_album_on_a_bad_link_does_not_trip_the_spend_guard);
  RUN_TEST(test_what_the_last_answer_cached_is_priced_as_cache);
  RUN_TEST(test_a_dead_link_ends_at_the_daily_cap_and_not_at_once);
  RUN_TEST(test_a_request_that_got_no_answer_is_counted);
  RUN_TEST(test_a_cut_answer_is_counted_beside_the_whole_one);
  RUN_TEST(test_sml5_a_lost_long_request_is_filed_at_a_long_ones_price);
  RUN_TEST(test_sml5_a_lost_request_is_no_long_one_by_a_guess);
  RUN_TEST(test_sml5_new_text_is_no_long_request_by_a_guess);
  RUN_TEST(test_sml5_a_lost_request_after_a_look_up_is_not_counted_low);
  RUN_TEST(test_sml5_a_long_request_before_a_shorter_one_is_filed_as_long);
  RUN_TEST(test_an_answer_that_reports_no_usage_is_filed_too);
  RUN_TEST(test_what_never_went_out_or_was_refused_is_not_counted);
}
}  // namespace una1

// Lane E2-FIX650, item 97: an answer that holds many connector calls the provider ran itself, and what the next message
// finds of the conversation. Included by main.cpp (its Device, the real Claude wire, a scripted head).
//
// The oracle is the provider's public rule (platform.claude.com, "Prompt caching", read 27 Dec 2026), as a small model over the
// bodies as sent: an entry is stored only at a mark; a read goes back from each mark, the last one first, over a limited number of
// blocks; calls that stand directly after each other are one, results too. The number is the measured one (two paid replays of
// these bodies on claude-haiku-5-5, 27 Dec 2026): an entry 21 blocks behind the mark was found, one 22 blocks behind was not.
#pragma once

namespace lookback {

struct Block {
  std::string kind;     // text, tool_use, tool_result, ..
  std::string text;     // of a text block
  bool marked = false;
  bool hour = false;    // the mark keeps its entry an hour, not five minutes
  bool opensMessage = false;
  bool user = false;
  size_t prefix = 0;    // of everything up to and with this block, the marks left out
};

// The blocks a mark can stand on, in the order the provider reads them: the system part (the tools stand ahead of it and
// count into its prefix), then the messages.
static std::vector<Block> blocksOf(const std::string& body) {
  ArduinoJson::JsonDocument d;
  TEST_ASSERT_FALSE(deserializeJson(d, body));
  std::vector<Block> out;
  size_t prefix = std::hash<std::string>()(json(d["tools"]));
  const auto add = [&](ArduinoJson::JsonVariantConst v, const char* role, bool opens) {
    Block b;
    b.kind = v["type"] | "";
    b.text = v["text"] | "";
    b.marked = !v["cache_control"].isNull();
    b.hour = std::string(v["cache_control"]["ttl"] | "") == "1h";
    b.opensMessage = opens;
    b.user = std::string(role) == "user";
    prefix = std::hash<std::string>()(std::to_string(prefix) + role + stripMarks(json(v)));
    b.prefix = prefix;
    out.push_back(b);
  };
  for (ArduinoJson::JsonVariantConst v : d["system"].as<ArduinoJson::JsonArrayConst>()) add(v, "system", false);
  for (ArduinoJson::JsonVariantConst m : d["messages"].as<ArduinoJson::JsonArrayConst>()) {
    bool first = true;
    for (ArduinoJson::JsonVariantConst v : m["content"].as<ArduinoJson::JsonArrayConst>()) {
      add(v, m["role"] | "", first);
      first = false;
    }
  }
  return out;
}

static bool onePosition(const Block& a, const Block& b) {
  return a.kind == b.kind && (a.kind == "tool_use" || a.kind == "tool_result");
}
constexpr int kBehind = 21;

// The provider's store: how many of a request's blocks it reads from it, then what it keeps of the request.
struct Store {
  std::set<size_t> kept;
  size_t from(const std::vector<Block>& b, size_t mark) const {
    for (int behind = 0; behind <= kBehind;) {
      if (kept.count(b[mark].prefix)) return mark + 1;
      if (!mark) return 0;
      if (!onePosition(b[mark - 1], b[mark])) ++behind;
      --mark;
    }
    return 0;
  }
  size_t read(const std::vector<Block>& b) const {
    size_t n = 0;
    for (size_t i = b.size(); i-- > 0;)
      if (b[i].marked) n = std::max(n, from(b, i));
    return n;
  }
  // The most any marks could read: the longest entry kept that this request still opens with.
  size_t most(const std::vector<Block>& b) const {
    for (size_t i = b.size(); i-- > 0;)
      if (kept.count(b[i].prefix)) return i + 1;
    return 0;
  }
  void keep(const std::vector<Block>& b) {
    for (const Block& x : b)
      if (x.marked) kept.insert(x.prefix);
  }
};

// The marks as every request carried them before the lane: the notes, the digests (the system part's last block), the last block
// ahead of the newest message, and the last block.
static std::vector<Block> markedAsBefore(std::vector<Block> b) {
  size_t newest = 0, system = 0;
  for (size_t i = 0; i < b.size(); ++i)
    if (b[i].user && b[i].opensMessage && b[i].text.rfind("[20", 0) == 0) newest = i;   // its time
  while (system < b.size() && !b[system].opensMessage) ++system;
  const bool hour = std::any_of(b.begin(), b.end(), [](const Block& x) { return x.hour; });
  for (size_t i = system; i < b.size(); ++i) b[i].marked = false;
  TEST_ASSERT_TRUE(newest > 0 && system > 0);
  b[system - 1].marked = true;
  for (size_t i = 0; i + 1 < b.size(); ++i) b[i].hour = hour;
  if (b[newest - 1].kind != "text" || b[newest - 1].opensMessage || !b[newest - 1].user) b[newest - 1].marked = true;
  b.back().marked = true;
  return b;
}
static std::string marksOf(const std::vector<Block>& b) {
  std::string s;
  for (size_t i = 0; i < b.size(); ++i)
    if (b[i].marked) s += std::to_string(i) + " ";
  return s;
}

// The same store with its lifetimes: an entry lives for five minutes or an hour from its mark, and from each time it is read.
struct TimedStore {
  struct Entry {
    uint64_t until = 0;
    uint32_t ttl = 0;
  };
  std::map<size_t, Entry> kept;
  // One request at `at`: the blocks it reads, then what it keeps.
  size_t ask(const std::vector<Block>& b, uint64_t at) {
    Store live;
    for (const auto& e : kept)
      if (e.second.until >= at) live.kept.insert(e.first);
    const size_t n = live.read(b);
    if (n) kept[b[n - 1].prefix].until = at + kept[b[n - 1].prefix].ttl;
    for (const Block& x : b) {
      if (!x.marked) continue;
      Entry& e = kept[x.prefix];
      const uint32_t ttl = x.hour ? 3600 : 300;
      e.ttl = e.until >= at ? std::max(e.ttl, ttl) : ttl;
      e.until = at + e.ttl;
    }
    return n;
  }
};
// The requests that read less than with the marks of before the lane, or carry more than four marks ("" none). One thing may be
// less: where neither finds anything of the conversation, the digests (the system part's last block), whose mark a request that
// needs the third one in the messages gave up.
struct Asked {
  std::string body;
  uint64_t at = 0;
};
static std::string readsLess(const std::vector<Asked>& sent) {
  TimedStore now, before;
  std::string red;
  for (size_t i = 0; i < sent.size(); ++i) {
    const std::vector<Block> b = blocksOf(sent[i].body), was = markedAsBefore(b);
    const size_t reads = now.ask(b, sent[i].at), read = before.ask(was, sent[i].at);
    const auto marks = std::count_if(b.begin(), b.end(), [](const Block& x) { return x.marked; });
    size_t system = 0;
    while (!b[system].opensMessage) ++system;
    const bool digestsOnly = read == system && reads + 1 == system;
    if ((reads < read && !digestsOnly) || marks > 4)
      red += " [" + std::to_string(i) + ": reads " + std::to_string(reads) + ", before " + std::to_string(read) + " of " +
             std::to_string(b.size()) + ", marks " + marksOf(b) + "before " + marksOf(was) + "]";
  }
  return red;
}
static std::vector<Asked> askedOf(const Device& dev) {
  std::vector<Asked> out;
  for (const Sent& x : dev.sent) out.push_back(Asked{x.body, x.at});
  return out;
}

// Claude's answer with `n` connector calls it ran: a text ahead of them, one between each two when `between`, one after them.
static std::string claudeRan(int n, bool between, const char* stop) {
  std::string c = R"({"type":"text","text":"Looking."})";
  for (int i = 0; i < n; ++i) {
    const std::string id = "mcptoolu_" + std::string(stop) + std::to_string(i);
    if (between && i) c += R"(,{"type":"text","text":"Then step )" + std::to_string(i) + R"(."})";
    c += R"(,{"type":"mcp_tool_use","id":")" + id + R"(","name":"search","server_name":"docs","input":{"q":)" + std::to_string(i) + "}}";
    c += R"(,{"type":"mcp_tool_result","tool_use_id":")" + id + R"(","is_error":false,"content":[{"type":"text","text":"row )" +
         std::to_string(i) + R"("}]})";
  }
  return R"({"id":"msg_1","type":"message","role":"assistant","model":"claude-haiku-5-5","content":[)" + c +
         R"(,{"type":"text","text":"Found it."}],"stop_reason":")" + stop +
         R"(","stop_sequence":null,"usage":{"input_tokens":20,"output_tokens":9}})";
}

// The turn before the next message: `n` connector calls (or rounds) in each of these.
enum class Shape {
  Plain,        // one answer, the calls directly after each other
  Between,      // a text between each two
  AfterTool,    // the device's own tool ran first, so the turn made two requests
  BesideTool,   // the same answer asks for a tool of the device's behind them
  Cut,          // the answer was cut and gone on from: two answers directly after each other
  CutTwice,     // the second was cut too: the device's line stands behind it
  Rounds,       // no connector: a tool of the device's in each of n rounds
  ThoughtFirst, // the same, and the head thought in the first round: the next message sends its thinking no more
  ThoughtAll,   // in every round
  OutsideFirst, // the first round read a file from outside: its short form in the next message
  kCount
};
constexpr int kCounts[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 14, 24};
static const char* name(Shape s) {
  static const char* const kNames[] = {"plain", "between", "after a tool", "beside a tool", "cut", "cut twice", "rounds",
                                       "thought first", "thought in all", "outside first"};
  return kNames[(int)s];
}
static sp::Step readFile(int i) { return sp::call("read_file", R"({"path":"notes/)" + std::to_string(i) + R"(.md"})"); }
// The head's answer of one round: what it thought, then a read of `path`.
static sp::Step thoughtThenRead(int i, const std::string& path) {
  const std::string n = std::to_string(i);
  return sp::raw(200, R"({"id":"msg_1","type":"message","role":"assistant","model":"claude-haiku-5-5","content":[)"
                      R"({"type":"thinking","thinking":"So.","signature":"sig)" + n + R"("},{"type":"tool_use","id":"toolu_t)" + n +
                      R"(","name":"read_file","input":{"path":")" + path +
                      R"("}}],"stop_reason":"tool_use","stop_sequence":null,"usage":{"input_tokens":20,"output_tokens":9}})");
}
static sp::Step roundOf(Shape s, int i) {
  if (s == Shape::ThoughtAll || (s == Shape::ThoughtFirst && !i)) return thoughtThenRead(i, "notes/" + std::to_string(i) + ".md");
  if (s == Shape::OutsideFirst && !i) return sp::call("read_file", R"({"path":"inbox/letter.md"})");
  return readFile(i);
}
static std::string besideTool(int n) {
  std::string a = claudeRan(n, false, "tool_use");
  const std::string end = R"({"type":"text","text":"Found it."}])";
  return a.replace(a.find(end), end.size(), R"({"type":"tool_use","id":"toolu_r1","name":"read_file","input":{"path":"notes/a.md"}}])");
}
static void ask(Device& dev, Shape s, int n) {
  std::vector<sp::Step> steps;
  if (s == Shape::AfterTool) steps.push_back(readFile(0));
  if (s == Shape::BesideTool) steps.push_back(sp::raw(200, besideTool(n)));
  if (s == Shape::Cut || s == Shape::CutTwice) steps.push_back(sp::raw(200, claudeRan(n, false, "max_tokens")));
  if (s <= Shape::AfterTool) dev.rawAnswer = claudeRan(n, s == Shape::Between, "end_turn");
  if (s == Shape::CutTwice) dev.rawAnswer = claudeRan(n / 2, false, "max_tokens");
  for (int i = 0; s >= Shape::Rounds && i < n; ++i) steps.push_back(roundOf(s, i));
  dev.say("1001", "ask", steps);
  dev.rawAnswer.clear();
}
// Two messages, the one with the calls, then the next, whose answer runs a tool of the device's too. `next`: the index of the
// next message's first request.
static std::vector<std::vector<Block>> conversation(Device& dev, Shape s, int n, size_t& next) {
  dev.cacheMin = 5;
  dev.connectors = {toolServer("docs", false)};
  dev.rules();
  dev.say("1001", "one");
  dev.pause(30);
  dev.say("1001", "two");
  dev.pause(30);
  ask(dev, s, n);
  dev.pause(30);
  next = dev.sent.size();
  dev.say("1001", "next", {readFile(99)});
  std::vector<std::vector<Block>> out;
  for (const Sent& x : dev.sent) out.push_back(blocksOf(x.body));
  return out;
}

// All of the conversation the provider still holds is found by the next message and by each request after it: nothing it holds is
// written a second time.
static void test_fix650_97_the_next_message_finds_all_the_provider_holds() {
  std::string red;
  for (int s = 0; s < (int)Shape::kCount; ++s) {
    std::string missed;
    for (const int n : kCounts) {
      Device dev;
      size_t next = 0;
      const auto sent = conversation(dev, (Shape)s, n, next);
      TEST_ASSERT_EQUAL(next + 2, sent.size());
      Store store;
      for (size_t i = 0; i < sent.size(); ++i) {
        if (i >= next && store.read(sent[i]) != store.most(sent[i]))
          missed += " " + std::to_string(n) + "(" + std::to_string(store.read(sent[i])) + " of " + std::to_string(store.most(sent[i])) + ")";
        store.keep(sent[i]);
      }
    }
    if (!missed.empty()) red += std::string("\n  ") + name((Shape)s) + ":" + missed;
  }
  TEST_ASSERT_EQUAL_STRING("", red.c_str());
}

// What is wrong with a request's marks, given what the provider holds ("" nothing): one that its marks of before serve keeps them;
// the others have one more, for which the digests' mark is given up: never more than four.
static std::string marksFault(const Store& store, const std::vector<Block>& now, bool& same) {
  const std::vector<Block> before = markedAsBefore(now);
  const bool found = store.read(before) == store.most(before);
  same = marksOf(before) == marksOf(now);
  size_t more = 0, less = 0, all = 0, digests = 0;
  while (!now[digests + 1].opensMessage) ++digests;
  for (size_t i = 0; i < now.size(); ++i) {
    all += now[i].marked;
    more += now[i].marked && !before[i].marked;
    less += before[i].marked && !now[i].marked;
  }
  const bool given = !now[digests].marked;
  if (found == same && all == 4 && (same || (more == 1 && less == 1 && given))) return std::string();
  return std::string(found ? "found" : "missed") + " before, marks " + marksOf(before) + "now " + marksOf(now);
}
static void test_fix650_97_only_a_request_that_would_miss_moves_its_mark() {
  int moved = 0, kept = 0;
  std::string red;
  for (int s = 0; s < (int)Shape::kCount; ++s)
    for (const int n : kCounts) {
      Device dev;
      size_t next = 0;
      const auto sent = conversation(dev, (Shape)s, n, next);
      Store store;
      for (size_t i = 0; i < next; ++i) store.keep(sent[i]);
      bool same = false;
      const std::string fault = marksFault(store, sent[next], same);
      ++(same ? kept : moved);
      if (!fault.empty()) red += "\n  " + std::string(name((Shape)s)) + ", " + std::to_string(n) + ": " + fault;
    }
  TEST_ASSERT_EQUAL_STRING("", red.c_str());
  TEST_ASSERT_TRUE(moved > 0 && kept > 0);
}

// The same two rules over generated turns: rounds of any mix of thinking, a text, connector calls the provider ran (with thinking
// between them) and one or more tools of the device's at once, some of them reading from outside.
static std::string generatedAnswer(std::mt19937& rng, int round, bool last) {
  const std::string r = std::to_string(round);
  std::string c;
  const auto add = [&c](const std::string& block) { c += (c.empty() ? "" : ",") + block; };
  const auto think = [&](const std::string& n) { add(R"({"type":"thinking","thinking":"So.","signature":"s)" + r + n + R"("})"); };
  if (rng() % 4 == 0) think("a");
  if (rng() % 2) add(R"({"type":"text","text":"Looking )" + r + R"(."})");
  for (int i = 0, ran = rng() % 5 ? 0 : 1 + (int)(rng() % 14); i < ran; ++i) {
    const std::string id = "mcptoolu_" + r + "x" + std::to_string(i);
    if (rng() % 8 == 0) think("b" + std::to_string(i));
    add(R"({"type":"mcp_tool_use","id":")" + id + R"(","name":"search","server_name":"docs","input":{"q":1}})");
    add(R"({"type":"mcp_tool_result","tool_use_id":")" + id + R"(","is_error":false,"content":[{"type":"text","text":"row"}]})");
  }
  for (int i = 0, tools = last ? 0 : 1 + (int)(rng() % 3 == 0 ? rng() % 3 : 0); i < tools; ++i)
    add(R"({"type":"tool_use","id":"toolu_)" + r + "x" + std::to_string(i) + R"(","name":"read_file","input":{"path":")" +
        (rng() % 6 ? "notes/" : "inbox/") + r + "-" + std::to_string(i) + R"(.md"}})");
  if (last) add(R"({"type":"text","text":"Done."})");
  return R"({"id":"msg_1","type":"message","role":"assistant","model":"claude-haiku-5-5","content":[)" + c + R"(],"stop_reason":")" +
         (last ? "end_turn" : "tool_use") + R"(","stop_sequence":null,"usage":{"input_tokens":20,"output_tokens":9}})";
}
static void test_fix650_97_generated_turns_are_found_and_only_a_miss_moves_a_mark() {
  int moved = 0, kept = 0;
  std::string red;
  for (uint32_t seed = 0; seed < 100; ++seed) {
    std::mt19937 rng(6500 + seed);
    Device dev;
    dev.cacheMin = seed % 3 ? 5 : 60;
    dev.connectors = {toolServer("docs", false)};
    dev.rules();
    dev.say("1001", "hello");
    Store store;
    size_t kept_ = 0;   // the requests the provider has seen
    for (int turn = 0; turn < 4; ++turn) {
      dev.pause(20 + rng() % 200);
      const int rounds = (int)(rng() % 3 ? rng() % 5 : rng() % 20);
      std::vector<sp::Step> steps;
      for (int i = 0; i < rounds; ++i) steps.push_back(sp::raw(200, generatedAnswer(rng, turn * 100 + i, false)));
      dev.rawAnswer = generatedAnswer(rng, turn * 100 + 99, true);
      const size_t opens = dev.sent.size();
      dev.say("1001", "message " + std::to_string(turn), steps);
      for (; kept_ < opens; ++kept_) store.keep(blocksOf(dev.sent[kept_].body));
      bool same = false;
      const std::vector<Block> now = blocksOf(dev.sent[opens].body);
      const std::string fault = marksFault(store, now, same);
      ++(same ? kept : moved);
      if (!fault.empty() || store.read(now) != store.most(now))
        red += "\n  seed " + std::to_string(seed) + ", turn " + std::to_string(turn) + ": reads " + std::to_string(store.read(now)) + " of " +
               std::to_string(store.most(now)) + " " + fault;
    }
  }
  TEST_ASSERT_EQUAL_STRING("", red.substr(0, 2000).c_str());
  TEST_ASSERT_TRUE_MESSAGE(moved >= 40 && kept >= 100, (std::to_string(moved) + " moved, " + std::to_string(kept) + " kept").c_str());
}

// The review of the item (27 Dec 2026): the moved mark's own request found the conversation, but nothing was stored for an hour at the
// previous turn's end, so a later message, or a later request of the same turn, read less than it had before the lane. A day of messages
// after the turn with the many blocks, quick ones and slow ones, with both lifetimes.
struct Day {
  const char* name;
  std::function<void(Device&)> turn;
};
static std::vector<sp::Step> rounds(int n, int thoughtAt) {
  std::vector<sp::Step> s;
  for (int i = 0; i < n; ++i) s.push_back(i == thoughtAt ? thoughtThenRead(i, "notes/" + std::to_string(i) + ".md") : readFile(i));
  return s;
}
static void test_fix650_97_no_request_reads_less_than_before() {
  const Day days[] = {
      {"eleven connector calls", [](Device& d) { ask(d, Shape::Plain, 11); }},
      {"fourteen rounds, thought in the first", [](Device& d) { ask(d, Shape::ThoughtFirst, 14); }},
      {"twenty-four rounds, thought in the thirteenth", [](Device& d) { d.say("1001", "ask", rounds(24, 12)); }},
      {"twelve rounds, then eleven connector calls",
       [](Device& d) {
         d.rawAnswer = claudeRan(11, false, "end_turn");
         d.say("1001", "ask", rounds(12, -1));
         d.rawAnswer.clear();
       }},
      {"the provider refused the thinking, the rest of the turn went without it",
       [](Device& d) {
         std::vector<sp::Step> s = rounds(14, 0);
         s.insert(s.begin() + 1, sp::httpError(400, R"({"type":"error","error":{"type":"invalid_request_error","message":"x"}})"));
         d.say("1001", "ask", s);
       }},
  };
  std::string red;
  for (const Day& day : days)
    for (const uint32_t minutes : {5u, 60u})
      for (const uint32_t gap : {60u, 240u, 900u}) {
        Device dev;
        dev.cacheMin = minutes;
        dev.connectors = {toolServer("docs", false)};
        dev.rules();
        dev.say("1001", "one");
        dev.pause(gap);
        day.turn(dev);
        for (int i = 0; i < 4; ++i) {
          dev.pause(i ? gap : 60);
          if (i == 2) ask(dev, Shape::BesideTool, 11);   // a later request of a turn that holds many blocks itself
          else dev.say("1001", "short " + std::to_string(i));
        }
        const std::string less = readsLess(askedOf(dev));
        if (!less.empty()) red += "\n  " + std::string(day.name) + ", " + std::to_string(minutes) + " min, every " + std::to_string(gap) + " s:" + less;
      }
  TEST_ASSERT_EQUAL_STRING("", red.substr(0, 3000).c_str());
}
// The same when the conversation once reached its body cap: the ladder's line stands and the open turn's thinking stays out of every
// request, so those requests were found with the marks of before.
static void test_fix650_97_the_ladders_line_costs_no_request_a_read() {
  txb::Battery b{plain::Dialect::AnthropicMessages};
  b.modelOverride = "claude-sonnet-5-5";
  b.stablePrefix = b.longCache = true;
  TEST_ASSERT_TRUE(b.boot().ok());
  std::vector<Asked> sent;
  const auto say = [&](const std::string& text, uint32_t gap, const std::vector<sp::Step>& steps) {
    b.advance(gap);
    const size_t from = b.model.requests().size();
    for (const sp::Step& s : steps) b.model.push(s);
    b.model.push(sp::say("ok"));
    plain::TurnOutcome out;
    TEST_ASSERT_TRUE(b.owner(text, out).ok());
    for (size_t i = from; i < b.model.requests().size(); ++i) sent.push_back(Asked{b.model.requests()[i].body, b.epoch});
  };
  const auto big = [](const std::string& tag, int bytes) {
    return sp::call("big_read", "{\"tag\":\"" + tag + "\",\"bytes\":" + std::to_string(bytes) + "}");
  };
  for (int i = 0; i < 4; ++i) say("read " + std::to_string(i), 60, {big("c" + std::to_string(i), 6000)});
  b.bodyCapLimit = (uint32_t)(b.model.last().body.size() - 2000);
  say("one more", 60, {});
  std::vector<sp::Step> steps;
  for (int i = 0; i < 14; ++i) {
    const std::string n = std::to_string(i);
    steps.push_back(sp::raw(200, R"({"id":"msg_1","type":"message","role":"assistant","model":"m","content":[)"
                                 R"({"type":"thinking","thinking":"So.","signature":"sig)" + n + R"("},{"type":"tool_use","id":"toolu_t)" + n +
                                 R"(","name":"big_read","input":{"tag":"t)" + n +
                                 R"(","bytes":200}}],"stop_reason":"tool_use","stop_sequence":null,"usage":{"input_tokens":20,"output_tokens":9}})"));
  }
  say("work", 60, steps);
  TEST_ASSERT_TRUE_MESSAGE(b.model.last().body.find("\"thinking\":\"So.") == std::string::npos, "the ladder's line does not stand");
  say("short 0", 60, {});
  say("short 1", 840, {});
  TEST_ASSERT_EQUAL_STRING("", readsLess(sent).c_str());
}
// And over generated days: every request of every turn, pauses of up to 50 minutes.
static void test_fix650_97_generated_days_read_no_less_than_before() {
  std::string red;
  for (uint32_t seed = 0; seed < 60; ++seed) {
    std::mt19937 rng(9700 + seed);
    Device dev;
    dev.cacheMin = seed % 2 ? 5 : 60;
    dev.connectors = {toolServer("docs", false)};
    dev.rules();
    dev.say("1001", "hello");
    for (int turn = 0; turn < 7; ++turn) {
      dev.pause(rng() % 2 ? 20 + rng() % 260 : 300 + rng() % 2700);
      const int n = (int)(rng() % 3 ? rng() % 4 : rng() % 18);
      std::vector<sp::Step> steps;
      for (int i = 0; i < n; ++i) steps.push_back(sp::raw(200, generatedAnswer(rng, turn * 100 + i, false)));
      dev.rawAnswer = generatedAnswer(rng, turn * 100 + 99, true);
      dev.say("1001", "message " + std::to_string(turn), steps);
    }
    const std::string less = readsLess(askedOf(dev));
    if (!less.empty()) red += "\n  seed " + std::to_string(seed) + ":" + less;
  }
  TEST_ASSERT_EQUAL_STRING("", red.substr(0, 2000).c_str());
}

// Every request that found the conversation before the lane, byte for byte: the messages part of the next message's two requests,
// as the tree before the lane wrote it (87ce9ab83), one line each. GOLDEN_UPDATE=1 writes the file again.
static uint64_t fnv64(const std::string& s) {
  uint64_t h = 1469598103934665603ULL;
  for (const char c : s) h = (h ^ (uint8_t)c) * 1099511628211ULL;
  return h;
}
static void test_fix650_97_requests_that_found_it_keep_every_byte() {
  const char* const path = "test/golden/e2_lookback_messages.txt";
  std::string got;
  for (int s = 0; s < (int)Shape::kCount; ++s)
    for (const int n : kCounts) {
      Device dev;
      size_t next = 0;
      const auto sent = conversation(dev, (Shape)s, n, next);
      Store store;
      for (size_t i = 0; i < next; ++i) store.keep(sent[i]);
      const std::vector<Block> before = markedAsBefore(sent[next]);
      if (store.read(before) != store.most(before)) continue;
      for (size_t i = next; i < next + 2; ++i) {
        const std::string part = dev.sent[i].body.substr(dev.sent[i].body.find("\"messages\":["));
        char line[96];
        std::snprintf(line, sizeof line, "%s %d.%d %zu %016llx\n", name((Shape)s), n, (int)(i - next) + 1, part.size(), (unsigned long long)fnv64(part));
        got += line;
      }
    }
  const char* e = std::getenv("GOLDEN_UPDATE");
  if (e && std::strcmp(e, "1") == 0) {
    FILE* f = std::fopen(path, "wb");
    TEST_ASSERT_NOT_NULL_MESSAGE(f, path);
    std::fwrite(got.data(), 1, got.size(), f);
    std::fclose(f);
  }
  std::string want;
  TEST_ASSERT_TRUE_MESSAGE(readAll(path, want), path);
  TEST_ASSERT_EQUAL_STRING(want.c_str(), got.c_str());
}

// The lengths the provider was seen to find and to miss (the paid replays): nine connector calls and ten rounds of a device tool are found
// with the marks of before, ten calls and eleven rounds are not.
static void test_fix650_97_the_mark_moves_from_the_length_the_provider_missed() {
  const struct { Shape s; int n; bool moves; } k[] = {{Shape::Plain, 9, false}, {Shape::Plain, 10, true}, {Shape::ThoughtAll, 10, false}, {Shape::ThoughtAll, 11, true}};
  for (const auto& c : k) {
    Device dev;
    size_t next = 0;
    const auto sent = conversation(dev, c.s, c.n, next);
    const std::string what = std::string(name(c.s)) + ", " + std::to_string(c.n);
    TEST_ASSERT_EQUAL_MESSAGE(c.moves, marksOf(markedAsBefore(sent[next])) != marksOf(sent[next]), what.c_str());
  }
}

}  // namespace lookback

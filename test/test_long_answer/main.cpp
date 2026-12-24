// test_long_answer - an answer that is longer than the device holds (lane E2-BIG1, nimbus/harness/long_answer.h), read in
// pieces of any size and then by both providers' own wires: what fits stays as it came; of one that does not, only a
// connector's result loses its end, on a whole character, and says how many bytes that was; the reply, the usage and every
// other string are read as they were sent, or the answer is refused.
#include <unity.h>

#include <algorithm>
#include <cstring>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "nimbus/harness/http.h"
#include "nimbus/harness/long_answer.h"
#include "nimbus/harness/plain/wire.h"
#include "nimbus/orch/tx/rules.h"
#include "nimbus/utf8.h"

using namespace agent;

namespace {

struct Rng {
  uint32_t s;
  uint32_t operator()(uint32_t n) {
    s = s * 1664525u + 1013904223u;
    return (s >> 8) % n;
  }
};

// A text as a provider writes it in JSON and as it reads, and where it may end: after any of its pieces.
struct Text {
  std::string raw, plain;
  std::vector<std::pair<size_t, size_t>> ends{{0, 0}};
  void add(const std::string& r, const std::string& p) {
    raw += r;
    plain += p;
    ends.emplace_back(raw.size(), plain.size());
  }
  void fill(size_t n, char c = 'a') {
    for (size_t i = 0; i < n; ++i) add(std::string(1, c), std::string(1, c));
  }
};
const std::vector<std::pair<std::string, std::string>> kPieces = {
    {"b", "b"},           {"\\n", "\n"},          {"\\\"", "\""},           {"\\\\", "\\"},
    {"\\/", "/"},         {"\\u00e9", "é"},  {"\\ud83d\\ude00", "\U0001F600"}, {"\\uDBFF\\uDFFF", "\U0010FFFF"},
    {"\\ud7ff", "퟿"}, {"é", "é"},   {"€", "€"},     {"\U0001F600", "\U0001F600"},
    {"\\u001a", "\x1A"},  {"7", "7"},             {"\\\\\\\"", "\\\""},     {"{\\\"type\\\":", "{\"type\":"}};
// (the last two are two and four pieces: a cut between them is right too)
void anyPiece(Text& t, Rng& rnd) {
  const size_t k = rnd((uint32_t)kPieces.size());
  if (k == 14) t.add("\\\\", "\\"), t.add("\\\"", "\"");
  else if (k == 15) t.add("{", "{"), t.add("\\\"", "\""), t.add("t", "t"), t.add("\\\"", "\""), t.add(":", ":");
  else t.add(kPieces[k].first, kPieces[k].second);
}
Text random(Rng& rnd, size_t bytes) {
  Text t;
  while (t.raw.size() < bytes) {
    if (rnd(3)) t.fill(1 + rnd(9));
    else anyPiece(t, rnd);
  }
  return t;
}

// One answer: a reply before and after each connector call.
std::string answer(bool claude, const std::vector<Text>& results, const std::string& more = "") {
  std::string s = claude ? R"({"id":"msg_1","type":"message","role":"assistant","model":"claude-haiku-5-5","content":[{"type":"text","text":"Looking é."})"
                         : R"({"object":"response","id":"resp_1","model":"gpt-5.6-luna","status":"completed","output":[)"
                           R"({"type":"message","id":"m0","role":"assistant","content":[{"type":"output_text","text":"Looking é."}]})";
  for (size_t i = 0; i < results.size(); ++i) {
    const std::string id = "c" + std::to_string(i);
    if (claude)
      s += R"(,{"type":"mcp_tool_use","id":")" + id + R"(","name":"read","server_name":"docs","input":{"q":")" + id + R"("}},{"type":"mcp_tool_result","tool_use_id":")" +
           id + R"(","is_error":false,"content":[{"type":"text","text":")" + results[i].raw + R"("}]},{"type":"text","text":" )" + id + R"( read."})";
    else
      s += R"(,{"type":"mcp_call","id":")" + id + R"(","server_label":"docs","name":"read","arguments":"{\"q\":\")" + id + R"(\"}","error":null,"output":")" +
           results[i].raw + R"("},{"type":"message","id":"m1","role":"assistant","content":[{"type":"output_text","text":" )" + id + R"( read."}]})";
  }
  return s + more + (claude ? R"(],"stop_reason":"end_turn","stop_sequence":null,"usage":{"input_tokens":2041,"output_tokens":93}})"
                            : R"(],"usage":{"input_tokens":2041,"output_tokens":93,"input_tokens_details":{"cached_tokens":0}}})");
}

struct Read {
  HttpResponse resp;
  bool room = true, shortened = false, tooLong = false;
};
// As the device's transport reads: until there is no room, or to the end.
Read read(const std::string& sent, size_t limit, const std::function<size_t()>& piece) {
  Read r;
  LongAnswer in(r.resp.body, limit);
  for (size_t at = 0; r.room && at < sent.size();) {
    const size_t n = std::min(piece(), sent.size() - at);
    r.room = in.add(sent.data() + at, n);
    at += n;
    TEST_ASSERT_TRUE_MESSAGE(r.resp.body.size() <= limit, "the body passed its limit");
    TEST_ASSERT_EQUAL_size_t(at, in.arrived());
  }
  r.shortened = in.shortened();
  r.tooLong = in.tooLong();
  r.resp.status = 200;
  return r;
}
Read read(const std::string& sent, size_t limit, size_t piece = 512) { return read(sent, limit, [piece] { return piece; }); }

plain::Status parse(bool claude, const Read& r, plain::ParsedStep& step) {
  const plain::WireCodec* w = nullptr;
  TEST_ASSERT_TRUE(plain::wireFor(claude ? plain::Dialect::AnthropicMessages : plain::Dialect::OpenAIResponses, w).ok());
  return w->parse(r.resp, step);
}

// What stands in the step of one result: the text, or its start and the line that says how many bytes are missing.
size_t expectResult(const Text& t, const plain::RanCall& got, const std::string& at) {
  if (!got.tail) {
    TEST_ASSERT_TRUE_MESSAGE(got.result == t.plain, (at + ": not as it was sent").c_str());
    return 0;
  }
  const size_t kept = got.result.size() - got.tail;
  const auto end = std::find_if(t.ends.begin(), t.ends.end(), [kept](const std::pair<size_t, size_t>& e) { return e.second == kept; });
  TEST_ASSERT_TRUE_MESSAGE(end != t.ends.end(), (at + ": cut inside a character or an escape, at " + std::to_string(kept)).c_str());
  TEST_ASSERT_TRUE_MESSAGE(got.result.compare(0, kept, t.plain, 0, kept) == 0, (at + ": other words").c_str());
  const size_t lost = t.raw.size() - end->first;
  TEST_ASSERT_EQUAL_STRING_MESSAGE(("\n[text continues: " + std::to_string(lost) + "B more: not kept]").c_str(), got.result.c_str() + kept, at.c_str());
  return lost;
}

// The whole step: the reply and the usage as they were sent, each result as above. Returns the bytes left out.
size_t expectStep(bool claude, const Read& r, const std::vector<Text>& results, const std::string& at) {
  TEST_ASSERT_TRUE_MESSAGE(nimbus::utf8Valid(r.resp.body), at.c_str());
  plain::ParsedStep step;
  const plain::Status st = parse(claude, r, step);
  TEST_ASSERT_TRUE_MESSAGE(st.ok(), (at + ": " + st.where).c_str());
  std::string said = "Looking é.";
  size_t lost = 0;
  TEST_ASSERT_EQUAL_MESSAGE((int)results.size(), (int)step.ran.size(), at.c_str());
  for (size_t i = 0; i < results.size(); ++i) {
    lost += expectResult(results[i], step.ran[i], at + ", result " + std::to_string(i));
    said += "\n c" + std::to_string(i) + " read.";
  }
  TEST_ASSERT_EQUAL_STRING_MESSAGE(said.c_str(), step.text.c_str(), at.c_str());
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(2041, step.usage.promptTokens, at.c_str());
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(93, step.usage.completionTokens, at.c_str());
  TEST_ASSERT_EQUAL_MESSAGE((int)plain::StopReason::EndTurn, (int)step.stop, at.c_str());
  return lost;
}

}  // namespace

void setUp() {}
void tearDown() {}

// The device's limit: a single result of 250 KB, and one that fills the body to its last byte.
static void test_an_answer_that_fits_stays_as_it_came() {
  constexpr size_t kLimit = 256 * 1024;
  for (const bool claude : {true, false}) {
    const size_t frame = answer(claude, {Text()}).size();
    for (const size_t bytes : {(size_t)250 * 1024, kLimit - frame}) {
      Text f;
      f.fill(bytes);
      const std::string sent = answer(claude, {f});
      TEST_ASSERT_TRUE(sent.size() <= kLimit);
      for (const size_t piece : {(size_t)512, (size_t)77}) {
        const Read r = read(sent, kLimit, piece);
        TEST_ASSERT_TRUE(r.room && !r.shortened);
        TEST_ASSERT_TRUE_MESSAGE(r.resp.body == sent, "an answer that fits was changed");
        TEST_ASSERT_EQUAL_size_t(0, expectStep(claude, r, {f}, "fits"));
      }
    }
    // One byte more: the result keeps half the limit, and all the rest is read.
    Text over;
    over.fill(kLimit - frame + 1);
    const Read r = read(answer(claude, {over}), kLimit);
    TEST_ASSERT_TRUE(r.room && r.shortened);
    const size_t lost = expectStep(claude, r, {over}, "one byte over");
    TEST_ASSERT_TRUE(over.raw.size() - lost >= kLimit / 2 - 32);
  }
}

// The place where the text is cut moves over every byte of every kind of piece, and the pieces read end at every byte.
static void test_a_cut_at_every_byte_ends_on_a_character() {
  constexpr size_t kLimit = 16384;   // the first cut keeps 8,192 B
  for (const bool claude : {true, false})
    for (size_t before = kLimit / 2 - 110; before <= kLimit / 2 + 20; ++before) {
      Text t;
      t.fill(before);
      for (const size_t k : {(size_t)6, (size_t)1, (size_t)7, (size_t)3, (size_t)11, (size_t)2, (size_t)8, (size_t)5, (size_t)10, (size_t)9, (size_t)12, (size_t)4})
        t.add(kPieces[k].first, kPieces[k].second);
      t.add("\\ud83d\\ude00", "\U0001F600"), t.add("\\ud83d\\ude00", "\U0001F600");
      t.fill(20000);
      const std::string sent = answer(claude, {t});
      for (const size_t piece : {(size_t)512, (size_t)(1 + before % 13)}) {
        const Read r = read(sent, kLimit, piece);
        TEST_ASSERT_TRUE(r.room && r.shortened);
        const size_t lost = expectStep(claude, r, {t}, "before " + std::to_string(before) + " piece " + std::to_string(piece));
        TEST_ASSERT_TRUE_MESSAGE(t.raw.size() - lost >= kLimit / 2 - 12, "more was left out than the last character");
      }
    }
}

// A text of escapes alone, cut again and again while it still arrives, in an escape too.
static void test_the_room_runs_out_again_and_again() {
  constexpr size_t kLimit = 40000;   // 20,000 B a string, then 15,000 and so on, to 4,743
  for (const bool claude : {true, false})
    for (size_t piece = 1; piece <= 40; ++piece) {
      std::vector<Text> all(6);
      for (size_t i = 0; i < all.size(); ++i)
        for (size_t k = 0; k < 1500; ++k) all[i].add(i % 2 ? "\\ud83d\\ude00" : "\\u0436", i % 2 ? "\U0001F600" : "ж");
      const Read r = read(answer(claude, all), kLimit, piece);
      TEST_ASSERT_TRUE(r.room && r.shortened);
      TEST_ASSERT_TRUE(expectStep(claude, r, all, "piece " + std::to_string(piece)) > 20000);
    }
}

// Any texts, any limit, pieces of any size.
static void test_any_answer_in_any_pieces() {
  size_t whole = 0, cut = 0, refused = 0;
  for (uint32_t seed = 1; seed <= 1200; ++seed) {
    Rng rnd{seed};
    const bool claude = rnd(2);
    const size_t limit = 12000 + rnd(50000), biggest = 200 + rnd(40000);
    std::vector<Text> all;
    for (size_t n = 1 + rnd(7); n; --n) all.push_back(random(rnd, 1 + rnd((uint32_t)biggest)));
    const std::string sent = answer(claude, all), at = "seed " + std::to_string(seed);
    const uint32_t most = 1 + rnd(512);
    const Read r = read(sent, limit, [&rnd, most] { return (size_t)1 + rnd(most); });
    TEST_ASSERT_EQUAL_MESSAGE(r.room && sent.size() <= limit, !r.shortened, at.c_str());
    if (r.room) {
      const size_t lost = expectStep(claude, r, all, at);
      TEST_ASSERT_EQUAL_MESSAGE(r.shortened, lost > 0, at.c_str());
      ++(r.shortened ? cut : whole);
      continue;
    }
    ++refused;   // only where every text at its shortest has no room
    size_t keep = limit / 2, least = answer(claude, std::vector<Text>(all.size())).size();
    while (keep / 4 * 3 >= 4096) keep = keep / 4 * 3;
    for (const Text& t : all) least += std::min(t.raw.size(), keep + 24);
    TEST_ASSERT_TRUE_MESSAGE(least + 512 + 16 > limit, (at + ": refused with room left").c_str());
    plain::ParsedStep step;
    TEST_ASSERT_FALSE_MESSAGE(parse(claude, r, step).ok(), at.c_str());
  }
  TEST_ASSERT_TRUE_MESSAGE(whole > 100 && cut > 100 && refused > 10,
                           (std::to_string(whole) + " whole, " + std::to_string(cut) + " cut, " + std::to_string(refused) + " refused").c_str());
}

// Anything else that lost its end is no answer: the wire refuses it, whatever else it holds.
static void test_only_a_connectors_result_may_lose_its_end() {
  constexpr size_t kLimit = 16384;
  const std::string x(30000, 'x');
  struct Case {
    const char* name;
    bool claude;
    std::string part;
  };
  const Case cases[] = {
      {"a reply", true, R"(,{"type":"text","text":")" + x + "\"}"},
      {"a call's arguments", true, R"(,{"type":"tool_use","id":"t1","name":"note","input":{"v":")" + x + "\"}}"},
      {"a connector call's arguments", true, R"(,{"type":"mcp_tool_use","id":"t1","name":"n","server_name":"s","input":{"v":")" + x + "\"}}"},
      {"a fetched page", true, R"(,{"type":"web_fetch_tool_result","tool_use_id":"t1","content":{"type":"web_fetch_result","content":{"source":{"data":")" + x + "\"}}}}"},
      {"a page's words", true, R"(,{"type":"web_search_tool_result","tool_use_id":"t1","content":[{"type":"web_search_result","encrypted_content":")" + x + "\"}]}"},
      {"text of another tool", true, R"(,{"type":"some_tool_result","tool_use_id":"t1","content":")" + x + "\"}"},
      {"a result's own fields", true, R"(,{"type":"mcp_tool_result","tool_use_id":"t1","note":")" + x + R"(","content":"ok"})"},
      {"a message", false, R"(,{"type":"message","id":"m9","role":"assistant","content":[{"type":"output_text","text":")" + x + "\"}]}"},
      {"a summary", false, R"(,{"type":"reasoning","id":"r1","summary":[{"type":"summary_text","text":")" + x + R"("}],"encrypted_content":"e"})"},
      {"arguments", false, R"(,{"type":"function_call","id":"f1","call_id":"f1","name":"note","arguments":")" + x + "\"}"},
      {"a connector call's arguments", false, R"(,{"type":"mcp_call","id":"t1","server_label":"s","name":"n","error":null,"output":"ok","arguments":")" + x + "\"}"},
      {"an error", false, R"(,{"type":"mcp_call","id":"t1","server_label":"s","name":"n","arguments":"{}","output":null,"error":")" + x + "\"}"},
      {"another item's output", false, R"(,{"type":"local_shell_call_output","id":"t1","output":")" + x + "\"}"},
  };
  for (const Case& c : cases) {
    const std::string sent = answer(c.claude, {}, c.part);
    plain::ParsedStep step;
    Read whole;
    whole.resp.status = 200;
    whole.resp.body = sent;
    TEST_ASSERT_TRUE_MESSAGE(parse(c.claude, whole, step).ok(), (std::string(c.name) + ": the case itself is no answer").c_str());
    const Read r = read(sent, kLimit);
    TEST_ASSERT_TRUE_MESSAGE(r.room && r.shortened, c.name);
    TEST_ASSERT_FALSE_MESSAGE(parse(c.claude, r, step).ok(), c.name);
  }
}

// Review B1: many results of a middle size, and one string of the model's own that is longer than the results may stay. What only
// comes back to the model later (thinking, its signature, OpenAI's encrypted reasoning) loses its end and is not kept, the rest
// is read; and the results are not cut shorter than they must be, so a reply is not the string that is cut.
static void test_the_models_own_long_strings_do_not_lose_the_answer() {
  struct Case {
    bool claude;
    int results;
    size_t each, own;
    const char* what;   // "": a reply of that size
    bool cut;           // whether the string of the model's own loses its end
  };
  const Case cases[] = {{true, 12, 24, 17 * 1024, "signature", false},  {true, 20, 16, 9 * 1024, "signature", false},
                        {true, 6, 60, 57600, "signature", true},        {true, 2, 100, 140 * 1024, "signature", true},
                        {true, 2, 100, 140 * 1024, "thinking", true},   {true, 2, 100, 140 * 1024, "data", true},
                        {false, 20, 16, 9 * 1024, "encrypted", false},  {false, 12, 24, 17 * 1024, "encrypted", false},
                        {false, 2, 100, 140 * 1024, "encrypted", true}, {false, 40, 8, 12 * 1024, "encrypted", true},
                        {true, 40, 8, 5 * 1024, "", false},             {false, 40, 8, 5 * 1024, "", false}};
  for (const Case& c : cases) {
    Text t;
    t.fill(c.each * 1024);
    const std::string own(c.own, 'o'), what = c.what, at = what + " " + std::to_string(c.results) + " x " + std::to_string(c.each) + " KB";
    std::string part;
    if (what == "signature") part = R"(,{"type":"thinking","thinking":"t","signature":")" + own + "\"}";
    if (what == "thinking") part = R"(,{"type":"thinking","thinking":")" + own + R"(","signature":"s"})";
    if (what == "data") part = R"(,{"type":"redacted_thinking","data":")" + own + "\"}";
    if (what == "encrypted") part = R"(,{"type":"reasoning","id":"rs_1","summary":[],"encrypted_content":")" + own + "\"}";
    if (what.empty()) part = c.claude ? R"(,{"type":"text","text":")" + own + "\"}" : R"(,{"type":"message","id":"m9","role":"assistant","content":[{"type":"output_text","text":")" + own + "\"}]}";
    part += c.claude ? R"(,{"type":"text","text":"Done."})" : R"(,{"type":"message","id":"m9","role":"assistant","content":[{"type":"output_text","text":"Done."}]})";
    const Read r = read(answer(c.claude, std::vector<Text>(c.results, t), part), 256 * 1024);
    TEST_ASSERT_TRUE_MESSAGE(r.room && r.shortened, at.c_str());
    plain::ParsedStep step;
    const plain::Status st = parse(c.claude, r, step);
    TEST_ASSERT_TRUE_MESSAGE(st.ok(), (at + ": " + st.where).c_str());
    TEST_ASSERT_EQUAL_MESSAGE(c.results, (int)step.ran.size(), at.c_str());
    TEST_ASSERT_EQUAL_MESSAGE(c.cut, r.resp.body.find(own) == std::string::npos, at.c_str());
    TEST_ASSERT_EQUAL_MESSAGE(what == "encrypted" && !c.cut, (int)step.meta.size(), at.c_str());
    TEST_ASSERT_TRUE_MESSAGE(step.text.size() > 5 && step.text.compare(step.text.size() - 5, 5, "Done.") == 0, at.c_str());
    if (what.empty()) TEST_ASSERT_TRUE_MESSAGE(step.text.find(own + "Done.") != std::string::npos, at.c_str());
    TEST_ASSERT_EQUAL_UINT32(2041, step.usage.promptTokens);
  }
}

// Before every connector call Claude's thinking is sent back: whole it is kept, without its end neither it nor what follows.
static void test_thinking_without_its_end_is_not_sent_back() {
  for (const size_t own : {(size_t)3000, (size_t)30000}) {
    const std::string sent = answer(true, {}, R"(,{"type":"thinking","thinking":"t","signature":")" + std::string(own, 'o') +
                                                  R"("},{"type":"tool_use","id":"t1","name":"note","input":{}},{"type":"thinking","thinking":"u","signature":"s"})" +
                                                  R"(,{"type":"some_tool_result","content":[)" + std::string(40000, ' ') + "]}");
    const size_t at = sent.find(R"({"type":"text","text":"Looking)");
    std::string first = sent;   // without the text before it, which ends the run by itself
    first.erase(at, sent.find("},", at) + 2 - at);
    const Read r = read(first, first.size() - (own > 3000 ? 100 : 0));
    plain::ParsedStep step;
    TEST_ASSERT_TRUE(parse(true, r, step).ok());
    TEST_ASSERT_EQUAL(own > 3000, r.shortened);
    TEST_ASSERT_EQUAL_MESSAGE(own > 3000 ? 0 : 2, (int)step.meta.size(), std::to_string(own).c_str());
  }
}

// A picture in a connector's result: its bytes are never kept, so nothing is said of them; the words beside it stay.
static void test_a_picture_in_a_result_costs_no_words() {
  const std::string sent = answer(true, {}, R"(,{"type":"mcp_tool_use","id":"t1","name":"shot","server_name":"s","input":{}},{"type":"mcp_tool_result","tool_use_id":"t1","content":[)"
                                            R"({"type":"text","text":"The page."},{"type":"image","source":{"type":"base64","data":")" +
                                                std::string(60000, 'A') + R"("}},{"type":"text","text":"Its end."}]})");
  const Read r = read(sent, 16384);
  TEST_ASSERT_TRUE(r.room && r.shortened);
  plain::ParsedStep step;
  TEST_ASSERT_TRUE(parse(true, r, step).ok());
  TEST_ASSERT_EQUAL(1, (int)step.ran.size());
  TEST_ASSERT_EQUAL_STRING("The page.\nIts end.", step.ran[0].result.c_str());
  TEST_ASSERT_EQUAL(0, (int)step.ran[0].tail);
}

// Review B4: of several texts in one result, the line stands right behind the one that lost its end, a whole one behind it is not
// taken for the cut one, and the last line names all that is missing. A picture between them is no text and says nothing.
static void test_the_line_stands_behind_the_text_that_lost_its_end() {
  namespace tx = nimbus::orch::tx;
  const std::string sent = answer(true, {}, R"(,{"type":"mcp_tool_use","id":"t1","name":"read","server_name":"s","input":{}},{"type":"mcp_tool_result","tool_use_id":"t1","content":[)"
                                            R"({"type":"text","text":"The start."},{"type":"text","text":")" + std::string(30000, 'a') +
                                            R"("},{"type":"image","source":{"type":"base64","data":")" + std::string(30000, 'A') +
                                            R"("}},{"type":"text","text":"The second is whole."},{"type":"text","text":")" + std::string(20000, 'b') + R"("}]})");
  const Read r = read(sent, 40000);
  TEST_ASSERT_TRUE(r.room && r.shortened);
  plain::ParsedStep step;
  TEST_ASSERT_TRUE(parse(true, r, step).ok());
  const std::string& got = step.ran[0].result;
  const size_t from = got.find("aaaa"), to = got.find_first_not_of('a', from), b0 = got.find("bbbb"), b1 = got.find_first_not_of('b', b0);
  const size_t lostA = 30000 - (to - from), lostB = 20000 - ((b1 == std::string::npos ? got.size() : b1) - b0);
  TEST_ASSERT_TRUE(lostA > 0);
  const std::string want = "The start.\n" + std::string(30000 - lostA, 'a') + tx::textNotKept((uint32_t)lostA) + "\nThe second is whole.\n" +
                           std::string(20000 - lostB, 'b') + tx::textNotKept((uint32_t)(lostA + lostB));
  TEST_ASSERT_EQUAL_STRING(want.c_str(), got.c_str());
  TEST_ASSERT_EQUAL(tx::textNotKept((uint32_t)(lostA + lostB)).size(), step.ran[0].tail);
}

// Short strings without number have no end to lose: nothing more is read, and what stands there is no answer.
static void test_an_answer_of_many_short_texts_has_no_room() {
  std::string part;
  for (int i = 0; i < 400; ++i) part += R"(,{"type":"text","text":")" + std::string(80, 'x') + "\"}";
  const Read r = read(answer(true, {}, part), 16384);
  TEST_ASSERT_TRUE(!r.room && r.tooLong);
  plain::ParsedStep step;
  TEST_ASSERT_FALSE(parse(true, r, step).ok());
}

// Too long: no room, or read to its end and shortened. One that broke off was shortened too, and is not (review B5): wherever it
// breaks, in a string that holds brackets too, but behind its last bracket.
static void test_an_answer_that_broke_off_is_not_too_long() {
  for (const bool claude : {true, false}) {
    Text t;
    for (int i = 0; i < 3000; ++i) t.add("}", "}"), t.add("]", "]"), t.add("\\\"", "\""), t.add("aaaa", "aaaa");
    const std::string sent = answer(claude, {t, t});
    const Read all = read(sent, 16384);
    TEST_ASSERT_TRUE(all.room && all.shortened && all.tooLong);
    TEST_ASSERT_TRUE(read(sent + " \n", 16384).tooLong);
    for (size_t lost = 1; lost < sent.size() - 17000; lost += lost < 700 ? 1 : 97) {
      const Read r = read(sent.substr(0, sent.size() - lost), 16384);
      TEST_ASSERT_TRUE_MESSAGE(r.room && r.shortened && !r.tooLong, std::to_string(lost).c_str());
    }
  }
  TEST_ASSERT_FALSE(read(answer(true, {Text()}), 16384).tooLong);
}

// A raw control byte is in no JSON string. The one that marks a shortened string, sent by a broken or hostile server: nothing of
// it goes into the body. Each such string used to come back a byte longer, behind the end of the body's memory.
static void test_the_servers_own_mark_is_never_taken() {
  constexpr size_t kLimit = 16384;
  std::string marks;
  for (int i = 0; i < 4000; ++i) marks += ",\"\x1A\"";
  for (size_t before = 17000; before < 17600; ++before) {
    std::string body;
    LongAnswer in(body, kLimit);
    const std::string sent = "[\"" + std::string(before, 'x') + "\"" + marks;
    bool room = true;
    for (size_t at = 0; room && at < sent.size(); at += 512) {
      room = in.add(sent.data() + at, std::min<size_t>(512, sent.size() - at));
      TEST_ASSERT_TRUE_MESSAGE(body.size() <= kLimit, "the body passed its limit");
    }
    TEST_ASSERT_FALSE_MESSAGE(room, "the server's mark was read on");
    TEST_ASSERT_TRUE_MESSAGE(body.find(",\"\x1A") == std::string::npos, "the server's mark stands in the body");
  }
  for (const bool claude : {true, false}) {   // in an answer that fits too: no result is said to be shortened by it
    Text t;
    t.add("half\x1A" "77", "half");
    const Read r = read(answer(claude, {t}), kLimit);
    plain::ParsedStep step;
    TEST_ASSERT_FALSE(r.room);
    TEST_ASSERT_FALSE(parse(claude, r, step).ok());
  }
}

// The mark ends a string and names how many bytes are gone. In any other form (a body that no reader of ours wrote, as on the
// hosted instance) it is a raw control byte, and the answer is no JSON: a result never ends early without a word.
static void test_a_mark_that_names_no_loss_is_no_mark() {
  for (const bool claude : {true, false})
    for (const char* tail : {"7", "", "0", "00", "4294967296", "7x", "-7"}) {
      Text t;
      t.add(std::string("half\x1A") + tail, "half");
      Read r;
      r.resp.status = 200;
      r.resp.body = answer(claude, {t});
      plain::ParsedStep step;
      TEST_ASSERT_EQUAL_MESSAGE(!std::strcmp(tail, "7"), parse(claude, r, step).ok(), tail);
    }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_an_answer_that_fits_stays_as_it_came);
  RUN_TEST(test_a_cut_at_every_byte_ends_on_a_character);
  RUN_TEST(test_the_room_runs_out_again_and_again);
  RUN_TEST(test_any_answer_in_any_pieces);
  RUN_TEST(test_only_a_connectors_result_may_lose_its_end);
  RUN_TEST(test_the_models_own_long_strings_do_not_lose_the_answer);
  RUN_TEST(test_thinking_without_its_end_is_not_sent_back);
  RUN_TEST(test_a_picture_in_a_result_costs_no_words);
  RUN_TEST(test_the_line_stands_behind_the_text_that_lost_its_end);
  RUN_TEST(test_an_answer_of_many_short_texts_has_no_room);
  RUN_TEST(test_an_answer_that_broke_off_is_not_too_long);
  RUN_TEST(test_the_servers_own_mark_is_never_taken);
  RUN_TEST(test_a_mark_that_names_no_loss_is_no_mark);
  return UNITY_END();
}

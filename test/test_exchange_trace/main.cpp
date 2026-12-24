#include <unity.h>

#include <ArduinoJson.h>
#include <cstring>
#include <fstream>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

#include "nimbus/exchange_trace.h"

using namespace nimbus::heapwatch;

void setUp() {}
void tearDown() {}

// A scripted exchange: each phase succeeds unless told to fail; the body sink takes
// whole slices until `bodyFailAt` bytes have gone out, then takes `partial` bytes of
// the failing slice.
struct FakeIo {
  bool connectOk = true, headOk = true, headersOk = true, bodyParses = true;
  int status = 200;
  size_t bodyFailAt = SIZE_MAX;
  size_t partial = 0;
  std::vector<size_t> slices;   // the size of every write the transport made
  int samples = 0;

  HeapSample sample() { ++samples; return {30000u - (uint32_t)samples, 15000u}; }
  bool connect() { return connectOk; }
  bool writeHead() { return headOk; }
  size_t writeBody(size_t off, size_t want) {
    slices.push_back(want);
    if (off + want > bodyFailAt) return partial;
    return want;
  }
  int readStatus() { return status; }
  bool readHeaders(int) { return headersOk; }
  bool readBody() { return bodyParses; }
};

struct Run {
  int code = -1;
  int finishes = 0;
  ExchangeTrace t;
};

static Run runOne(FakeIo& io, uint32_t body) {
  Run r;
  r.t.host = "api.anthropic.com";
  r.t.path = "/v1/messages";
  r.t.body = body;
  r.t.pre = {24760, 11764};
  r.code = tracedExchange(io, r.t, [&](ExchangeTrace& t) {
    ++r.finishes;
    t.done = {24600, 11764};
  });
  return r;
}

// ---- one line per exit stage ----------------------------------------------------

static void test_every_request_stage_finishes_exactly_once() {
  struct Case { const char* name; Stage want; int wantCode; void (*arm)(FakeIo&); };
  const Case cases[] = {
      {"connect", Stage::Connect, 0, [](FakeIo& io) { io.connectOk = false; }},
      {"head", Stage::Head, 0, [](FakeIo& io) { io.headOk = false; }},
      {"read", Stage::Read, 0, [](FakeIo& io) { io.status = 0; }},
      {"headers", Stage::Headers, 200, [](FakeIo& io) { io.headersOk = false; }},
      {"parse", Stage::Parse, 200, [](FakeIo& io) { io.bodyParses = false; }},
      {"ok", Stage::None, 200, [](FakeIo&) {}},
  };
  for (const Case& c : cases) {
    FakeIo io;
    c.arm(io);
    const Run r = runOne(io, 71508);
    TEST_ASSERT_EQUAL_MESSAGE(1, r.finishes, c.name);
    TEST_ASSERT_EQUAL_MESSAGE((int)c.want, (int)r.t.fail, c.name);
    TEST_ASSERT_EQUAL_MESSAGE(c.wantCode, r.code, c.name);
    const std::string line = r.t.line();
    TEST_ASSERT_NOT_NULL_MESSAGE(std::strstr(line.c_str(), (std::string(" fail=") + stageName(c.want)).c_str()), c.name);
    TEST_ASSERT_NOT_NULL(std::strstr(line.c_str(), " af=0 min=- at=0 ms=0"));
  }
}

// Property over every slice index of a field-sized body (71,508 B = 18 slices): a
// failure in slice k finishes once, names body@<bytes out>, and the error says
// "after N of M bytes" with N the exact count, never the old "0/M bytes written".
static void test_body_failure_at_every_slice_is_named_with_its_byte_count() {
  const uint32_t body = 71508;
  const size_t nSlices = (body + kBodySliceBytes - 1) / kBodySliceBytes;
  for (size_t k = 0; k < nSlices; ++k) {
    for (size_t partial : {(size_t)0, (size_t)100}) {
      FakeIo io;
      io.bodyFailAt = k * kBodySliceBytes;
      io.partial = partial;
      const Run r = runOne(io, body);
      TEST_ASSERT_EQUAL(1, r.finishes);
      TEST_ASSERT_EQUAL(0, r.code);
      TEST_ASSERT_EQUAL((int)Stage::Body, (int)r.t.fail);
      const uint32_t sent = (uint32_t)(k * kBodySliceBytes + partial);
      TEST_ASSERT_EQUAL_UINT32(sent, r.t.bodySent);
      TEST_ASSERT_EQUAL((int)k + 1, (int)io.slices.size());   // stops at the failing slice
      for (size_t w : io.slices) TEST_ASSERT_TRUE(w <= kBodySliceBytes);
      char want[64];
      snprintf(want, sizeof(want), " fail=body@%u ", (unsigned)sent);
      TEST_ASSERT_NOT_NULL(std::strstr(r.t.line().c_str(), want));
      const std::string err = stageError(r.t, nullptr, nullptr, false);
      snprintf(want, sizeof(want), "after %u of %u bytes", (unsigned)sent, (unsigned)body);
      TEST_ASSERT_NOT_NULL(std::strstr(err.c_str(), want));
      TEST_ASSERT_NOT_NULL(std::strstr(err.c_str(), "body truncated"));   // "unsent" marker kept
      TEST_ASSERT_NULL(std::strstr(err.c_str(), "bytes written"));
      TEST_ASSERT_NULL(std::strstr(err.c_str(), "low memory"));   // no evidence, not starved
    }
  }
}

// A healthy body goes out as whole 4,096 B slices plus one tail, covering it exactly.
static void test_slices_cover_the_body_exactly() {
  for (uint32_t body : {1u, 4095u, 4096u, 4097u, 64339u, 71508u}) {
    FakeIo io;
    const Run r = runOne(io, body);
    TEST_ASSERT_EQUAL((int)Stage::None, (int)r.t.fail);
    size_t sum = 0;
    for (size_t i = 0; i < io.slices.size(); ++i) {
      sum += io.slices[i];
      if (i + 1 < io.slices.size()) TEST_ASSERT_EQUAL((int)kBodySliceBytes, (int)io.slices[i]);
    }
    TEST_ASSERT_EQUAL_UINT32(body, (uint32_t)sum);
    TEST_ASSERT_EQUAL_UINT32(body, r.t.bodySent);
  }
  FakeIo io;   // a body-less request writes no slice and takes no post-write sample
  const Run r = runOne(io, 0);
  TEST_ASSERT_EQUAL(0, (int)io.slices.size());
  TEST_ASSERT_EQUAL_UINT32(0, r.t.wrote.free);
}

// Counter-test for the analyzers: a healthy line keeps today's fields in today's
// order, so the scripts that parse "heaptrace <host><path> body= pre= conn= wrote=
// done=" still match it; the new fields only append.
static void test_healthy_line_keeps_the_field_order() {
  FakeIo io;
  Run r = runOne(io, 71508);
  r.t.minFree = 18000;
  r.t.atMs = 42651042;
  r.t.durMs = 1712;
  const std::string line = r.t.line();
  const std::regex today(
      "^transport: heaptrace (\\S+) body=(\\d+) pre=(\\d+)/(\\d+) conn=(\\d+)/(\\d+) "
      "wrote=(\\d+)/(\\d+) done=(\\d+)/(\\d+)");
  std::smatch m;
  TEST_ASSERT_TRUE_MESSAGE(std::regex_search(line, m, today), line.c_str());
  TEST_ASSERT_EQUAL_STRING("api.anthropic.com/v1/messages", m[1].str().c_str());
  TEST_ASSERT_EQUAL_STRING("71508", m[2].str().c_str());
  TEST_ASSERT_EQUAL_STRING("24760", m[3].str().c_str());
  TEST_ASSERT_EQUAL_STRING("11764", m[4].str().c_str());
  const std::string tail = line.substr((size_t)m.length(0));
  TEST_ASSERT_EQUAL_STRING(" fail=none af=0 min=18000 at=42651042 ms=1712 wms=0 pms=0", tail.c_str());
}

// Lane W: the upload's time and its pacing are the line's last two fields (after every
// field the analysis scripts read by position), and the line stays under 320 B with every
// field at its widest and the longest host and path, ending whole.
static void test_upload_and_pacing_ride_last_and_the_line_stays_short() {
  FakeIo io;
  Run r = runOne(io, 389000);
  r.t.wms = 5571;
  r.t.pms = 3400;
  std::string line = r.t.line();
  const std::regex last(" wms=(\\d+) pms=(\\d+)$");
  std::smatch m;
  TEST_ASSERT_TRUE_MESSAGE(std::regex_search(line, m, last), line.c_str());
  TEST_ASSERT_EQUAL_STRING("5571", m[1].str().c_str());
  TEST_ASSERT_EQUAL_STRING("3400", m[2].str().c_str());
  ExchangeTrace w;
  const std::string host = "app.cumulo-nimbus.ai";
  const std::string path = "/router/anthropic/v1/messages?beta=" + std::string(200, 'p');
  w.host = host.c_str();
  w.path = path.c_str();
  w.body = w.bodySent = UINT32_MAX - 1;
  w.pre = w.conn = w.wrote = w.done = {UINT32_MAX, UINT32_MAX};
  w.fail = Stage::Body;
  w.af = w.minFree = w.atMs = w.durMs = w.wms = w.pms = UINT32_MAX - 1;
  line = w.line();
  TEST_ASSERT_TRUE_MESSAGE(line.size() < kTraceLineMax, line.c_str());
  TEST_ASSERT_TRUE_MESSAGE(line.rfind("transport: heaptrace app.cumulo-nimbus.ai/router/", 0) == 0, line.c_str());
  TEST_ASSERT_TRUE_MESSAGE(std::regex_search(line, m, last), line.c_str());
}

// The durable upload line: bodies of 100 KB or more, at most one per 30 s.
static void test_up_line_for_large_bodies_rate_limited() {
  ExchangeTrace t;
  t.body = t.bodySent = 389000;
  t.wms = 5571;
  t.pms = 3400;
  TEST_ASSERT_EQUAL_STRING("transport: up 389000 B in 5571 ms, paced 3400", upLine(t).c_str());
  TEST_ASSERT_TRUE(upLineDue(t, 1000, 0));
  TEST_ASSERT_FALSE(upLineDue(t, 20000, 1000));
  TEST_ASSERT_TRUE(upLineDue(t, 31000, 1000));
  t.body = kUpLineMinBytes - 1;
  TEST_ASSERT_FALSE(upLineDue(t, 1000, 0));
  t.body = kUpLineMinBytes;
  t.fail = Stage::Connect;   // nothing went up
  TEST_ASSERT_FALSE(upLineDue(t, 1000, 0));
}

// ---- error texts and evidence ---------------------------------------------------

static void test_errors_keep_the_markers_and_name_evidence() {
  ExchangeTrace t;
  t.body = 71508;
  FailRecord last{};
  last.size = 1600;
  last.caps = (1u << 3) | (1u << 11);

  t.fail = Stage::Connect;
  TEST_ASSERT_EQUAL_STRING("connect failed", stageError(t, nullptr, nullptr, false).c_str());
  TEST_ASSERT_EQUAL_STRING("connect failed: low memory", stageError(t, nullptr, nullptr, true).c_str());
  t.af = 2;
  TEST_ASSERT_EQUAL_STRING("connect failed: low memory (alloc failed 1600 B DMA|INTERNAL)",
                           stageError(t, nullptr, &last, false).c_str());
  t.af = 0;

  t.fail = Stage::Head;
  TEST_ASSERT_EQUAL_STRING("request head write failed", stageError(t, nullptr, nullptr, false).c_str());

  t.fail = Stage::Body;
  t.bodySent = 8192;
  t.af = 1;
  TEST_ASSERT_EQUAL_STRING(
      "request body truncated: write failed after 8192 of 71508 bytes: low memory (alloc failed "
      "1600 B DMA|INTERNAL)",
      stageError(t, nullptr, &last, false).c_str());
  t.af = 0;

  t.fail = Stage::Read;   // a missing response was never tagged low memory without evidence
  TEST_ASSERT_EQUAL_STRING("no response", stageError(t, nullptr, nullptr, true).c_str());
  t.af = 1;
  TEST_ASSERT_EQUAL_STRING("no response: low memory (alloc failed)",
                           stageError(t, nullptr, nullptr, false).c_str());
  t.af = 0;

  t.fail = Stage::Headers;   // the status line came: a cut response, not a missing one
  TEST_ASSERT_EQUAL_STRING("response headers cut short", stageError(t, nullptr, nullptr, true).c_str());

  t.fail = Stage::Parse;
  TEST_ASSERT_EQUAL_STRING("response parse failed: IncompleteInput",
                           stageError(t, "IncompleteInput", nullptr, false).c_str());
  TEST_ASSERT_EQUAL_STRING("response parse failed: NoMemory (low memory)",
                           stageError(t, "NoMemory", nullptr, true).c_str());
  t.fail = Stage::None;
  TEST_ASSERT_EQUAL_STRING("", stageError(t, nullptr, nullptr, true).c_str());
}

// The forensic predicate: failures, failed allocations and near-floor samples are
// durable evidence; a healthy exchange is not, and the unset post-write sample of a
// body-less request never counts as a reading.
static void test_abnormal_predicate() {
  ExchangeTrace t;
  t.pre = {24000, 11000};
  t.conn = {23000, 10000};
  t.done = {24000, 11000};
  TEST_ASSERT_FALSE(t.abnormal());   // wrote stays (0,0): not a reading
  t.minFree = 12288;
  TEST_ASSERT_FALSE(t.abnormal());
  t.minFree = 12287;
  TEST_ASSERT_TRUE(t.abnormal());
  t.minFree = UINT32_MAX;
  t.conn = {23000, 7156};
  TEST_ASSERT_TRUE(t.abnormal());
  t.conn = {23000, 10000};
  t.af = 1;
  TEST_ASSERT_TRUE(t.abnormal());
  t.af = 0;
  t.fail = Stage::Parse;
  TEST_ASSERT_TRUE(t.abnormal());
}

// Review L8 of lane E2-TLS1: a question (a GET) is asked again and again while an agent runs, 23 times a minute. On a board
// whose largest free block is a little under 8 KB, as in a healthy exchange of v5.1.0 (36612/8180), each of them went to the
// lasting log, which without a card holds 7 minutes of that. It is there when it failed or an allocation did; else in the
// RAM ring and on the console.
static void test_a_question_is_lasting_evidence_only_when_something_failed() {
  ExchangeTrace t;
  t.pre = t.conn = t.done = {36612, 8180};
  t.minFree = 11000;
  TEST_ASSERT_TRUE(t.abnormal());
  t.question = true;
  TEST_ASSERT_FALSE(t.abnormal());
  t.af = 1;
  TEST_ASSERT_TRUE(t.abnormal());
  t.af = 0;
  for (const Stage s : {Stage::Connect, Stage::Head, Stage::Body, Stage::Read, Stage::Headers, Stage::Parse}) {
    t.fail = s;
    TEST_ASSERT_TRUE(t.abnormal());
  }
  // The new engine's transport says which exchange is one, before anything can fail.
  std::ifstream in("src/agent/transport_tls.cpp");
  std::stringstream src;
  src << in.rdbuf();
  const std::string s = src.str();
  const size_t made = s.find("ExchangeTrace trace;"), said = s.find("trace.question = req.method == \"GET\";", made);
  TEST_ASSERT_TRUE(made != std::string::npos && said < s.find("tracedExchange(io, trace", made));
  const size_t gate = s.rfind("#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2", said);
  TEST_ASSERT_TRUE(gate > made && gate != std::string::npos);
  // Lane E2-BIG1: a model's answer goes through the reader that test_long_answer tests, at the device's limit, and one that
  // passed the limit says so; any other whole-body answer (a file, a page) is read as before.
  const size_t reader = s.find("bool readAnswer() {"), body = s.find("bool readBody() {", reader);
  for (const char* line : {"LongAnswer answer(out->body, kMaxResponseBody);", "room = answer.add((const char*)buf, (size_t)n);",
                           "out->tooLong = !room || answer.shortened();", "out->arrived = answer.arrived();"})
    TEST_ASSERT_TRUE_MESSAGE(s.find(line, reader) < body, line);
  TEST_ASSERT_TRUE(s.find("if (!doc && req.shortenTexts) return readAnswer();", body) < s.find("if (!doc) {", body));
}

// ---- the retained-document guard ------------------------------------------------
// The device runs exactly this pair after a whole stream parse:
// retainedTooLarge(measureJson(doc)). One string holds at most 65,535 B
// (ARDUINOJSON_STRING_LENGTH_SIZE 2; a longer one fails the parse as NoMemory), so a
// kept document passes the cap only through many fields, such as a content array.
// A response body with `blocks` strings of 60,000 B under `key`, beside a small id.
static std::string bodyWith(const char* key, int blocks) {
  std::string b = std::string("{\"id\":\"msg_1\",\"") + key + "\":[";
  for (int i = 0; i < blocks; i++) b += std::string(i ? ",\"" : "\"") + std::string(60000, 'x') + "\"";
  return b + "]}";
}
// What the transport's streaming parse keeps: the fields the caller's filter names.
static size_t keptBytes(const std::string& body, const char* keep) {
  JsonDocument filter;
  filter["id"] = true;
  filter[keep][0] = true;   // every element of the array
  JsonDocument doc;
  const DeserializationError derr = deserializeJson(doc, body, DeserializationOption::Filter(filter));
  TEST_ASSERT_FALSE_MESSAGE(derr, derr.c_str());
  return measureJson(doc);
}

// A body whose kept fields are over the cap fires, naming the retained size in the
// text the provider layer types as a body too large to hold. The measure sees what
// was kept, where JsonDocument::memoryUsage() reported 0 for the same document.
static void test_retained_guard_fires_over_the_cap() {
  const size_t kept = keptBytes(bodyWith("content", 9), "content");   // 540,000 B of text
  TEST_ASSERT_TRUE(kept > kMaxRetainedBytes);
  const std::string want = "response too large for the device (" + std::to_string(kept) + " B retained)";
  TEST_ASSERT_EQUAL_STRING(want.c_str(), retainedTooLarge(kept).c_str());
  // The boundary: one byte over fires, exactly the cap does not.
  TEST_ASSERT_FALSE(retainedTooLarge(kMaxRetainedBytes + 1).empty());
  TEST_ASSERT_TRUE(retainedTooLarge(kMaxRetainedBytes).empty());
}

// Under the cap it stays quiet. And a body over the cap whose big fields the filter
// drops is quiet too: the guard bounds what is kept, never what streamed past (any
// response size stays safe).
static void test_retained_guard_quiet_under_the_cap() {
  const size_t small = keptBytes(bodyWith("content", 1), "content");
  TEST_ASSERT_TRUE(small > 60000);
  TEST_ASSERT_EQUAL_STRING("", retainedTooLarge(small).c_str());
  const size_t filtered = keptBytes(bodyWith("blob", 9), "content");
  TEST_ASSERT_TRUE(filtered < 64);
  TEST_ASSERT_EQUAL_STRING("", retainedTooLarge(filtered).c_str());
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_every_request_stage_finishes_exactly_once);
  RUN_TEST(test_body_failure_at_every_slice_is_named_with_its_byte_count);
  RUN_TEST(test_slices_cover_the_body_exactly);
  RUN_TEST(test_healthy_line_keeps_the_field_order);
  RUN_TEST(test_errors_keep_the_markers_and_name_evidence);
  RUN_TEST(test_abnormal_predicate);
  RUN_TEST(test_a_question_is_lasting_evidence_only_when_something_failed);
  RUN_TEST(test_retained_guard_fires_over_the_cap);
  RUN_TEST(test_retained_guard_quiet_under_the_cap);
  RUN_TEST(test_upload_and_pacing_ride_last_and_the_line_stays_short);
  RUN_TEST(test_up_line_for_large_bodies_rate_limited);
  return UNITY_END();
}

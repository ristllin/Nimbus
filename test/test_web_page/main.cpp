// test_web_page (lane E2-SIZE1) - the page the device sends is the page the fragments make.
//
// An image links the page's bodies as gzip (include/web/page_gz.h, tools/gen_web_page.py), not the readable
// fragments. Here the real compiler reads the fragments once per engine (engine1.cpp, engine2.cpp), the real route
// code (src/net/web_page.cpp) answers a stand-in request, its answer is written as the server writes it, and the
// relay's own response parser reads it back: the unpacked body must be the compiled page, byte for byte.
#include <strings.h>   // strcasecmp
#include <unity.h>

#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "../../include/web/ui_logo.h"
#include "../../src/net/web_admission.h"
#include "nimbus/cloud/http_replay.h"
#include "nimbus/cloud/loopback_target.h"
#include "nimbus/inflate.h"
#include "nimbus/net/page_split.h"
#include "page_of_engine.h"

using nimbus::cloud::http_replay::ResponseParser;

// The admission, as the device decides it (web_admission.cpp): busy sends nothing here, a trickle now and then has
// nothing to give and is asked again.
static bool g_busy = false;
static size_t g_admitted = 0;
namespace nimbus::net::admission {
bool admit(AsyncWebServerRequest*, size_t bodyBytes, bool, AwsResponseFiller& filler) {
  if (g_busy) return false;
  g_admitted = bodyBytes;
  AwsResponseFiller inner = filler;
  auto calls = std::make_shared<int>(0);
  filler = [inner, calls](uint8_t* b, size_t cap, size_t at) -> size_t {
    return ++*calls % 3 == 0 ? RESPONSE_TRY_AGAIN : inner(b, cap, at);
  };
  return true;
}
}  // namespace nimbus::net::admission

void setUp() { g_busy = false; }
void tearDown() {}

static std::string readFile(const char* path) {
  std::string out;
  if (FILE* f = std::fopen(path, "rb")) {
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
    std::fclose(f);
  }
  return out;
}

static std::string unpacked(const uint8_t* gz, size_t n) {
  std::string out(nimbus::gz::unpackedSize(gz, n), '\0');
  nimbus::gz::Tables t;
  const size_t got = nimbus::gz::unpack(gz, n, reinterpret_cast<uint8_t*>(&out[0]), out.size(), t);
  TEST_ASSERT_GREATER_THAN_UINT32_MESSAGE(0, (uint32_t)got, "the body is not one whole gzip member");
  return out;
}

using Headers = nimbus::cloud::http_replay::Headers;
static std::string header(const Headers& hs, const char* name) {
  for (const auto& h : hs)
    if (!strcasecmp(h.first.c_str(), name)) return h.second;
  return "(none)";
}

struct Answer {
  Headers headers;
  std::string body;   // unpacked
  size_t packed = 0;
};

// The route's answer, off the socket through the relay's parser, `slice` bytes at a time.
static Answer ask(void (*route)(AsyncWebServerRequest*), size_t offer, size_t slice) {
  AsyncWebServerRequest r;
  route(&r);
  TEST_ASSERT_NOT_NULL(r.sent.get());
  const std::string wire = r.sent->wire(offer);
  ResponseParser rp(nimbus::cloud::kLoopbackMaxRespBody);
  for (size_t at = 0; at < wire.size(); at += slice)
    rp.feed(reinterpret_cast<const uint8_t*>(wire.data()) + at, std::min(slice, wire.size() - at));
  rp.endOfStream();
  TEST_ASSERT_TRUE(rp.complete());
  TEST_ASSERT_FALSE(rp.overflow());
  TEST_ASSERT_EQUAL_INT(200, rp.status());
  return {rp.headers(), unpacked(rp.body().data(), rp.body().size()), rp.body().size()};
}

static std::vector<EnginePage> pages() { return {engine1Page(), engine2Page()}; }

static void expectSame(const std::string& want, const std::string& got, const char* what) {
  TEST_ASSERT_EQUAL_UINT32_MESSAGE((uint32_t)want.size(), (uint32_t)got.size(), what);
  TEST_ASSERT_TRUE_MESSAGE(want == got, what);
}

static void test_both_bodies_of_both_engines_are_the_compiled_page() {
  for (const EnginePage& p : pages()) {
    size_t off = 0, n = 0;
    TEST_ASSERT_TRUE(nimbus::net::pageScriptBody(p.script.data(), p.script.size(), off, n));
    // One byte at a time would take minutes: a small prime, one segment, and a whole send buffer.
    for (const auto& io : std::vector<std::pair<size_t, size_t>>{{1009, 577}, {1436, 1460}, {5744, 4096}}) {
      expectSame(p.html + nimbus::net::kPageScriptTag, ask(p.sendPage, io.first, io.second).body, "GET /");
      expectSame(p.script.substr(off, n), ask(p.sendScript, io.first, io.second).body, "GET /app.js");
    }
  }
}

static void test_the_engine_2_page_is_the_blessed_snapshot() {
  const EnginePage p = engine2Page();
  std::string html = ask(p.sendPage, 1436, 1460).body;
  const std::string tag = nimbus::net::kPageScriptTag;
  TEST_ASSERT_TRUE(html.size() > tag.size() && html.compare(html.size() - tag.size(), tag.size(), tag) == 0);
  html.resize(html.size() - tag.size());
  const std::string page = html + nimbus::net::kPageScriptOpen + ask(p.sendScript, 1436, 1460).body + nimbus::net::kPageScriptClose;
  expectSame(readFile("tools/webui_page.snapshot"), page, "tools/webui_page.snapshot");
}

// Both engines' files are one file apart: an engine-1 image must not get the engine-2 page or the reverse.
static void test_the_two_engines_have_their_own_page() {
  const EnginePage e1 = engine1Page(), e2 = engine2Page();
  TEST_ASSERT_TRUE(e1.html != e2.html && e1.script != e2.script);
  TEST_ASSERT_TRUE(ask(e1.sendPage, 1436, 1460).body.find("id=spendSec") == std::string::npos);
  TEST_ASSERT_TRUE(ask(e2.sendPage, 1436, 1460).body.find("id=spendSec") != std::string::npos);
}

static void test_the_heads_say_gzip_and_keep_the_cache_rules() {
  for (const EnginePage& p : pages()) {
    const Answer page = ask(p.sendPage, 1436, 1460), js = ask(p.sendScript, 1436, 1460);
    for (const Answer* a : {&page, &js}) {
      TEST_ASSERT_EQUAL_STRING("gzip", header(a->headers, "content-encoding").c_str());
      TEST_ASSERT_EQUAL_STRING("no-store", header(a->headers, "cache-control").c_str());
    }
    TEST_ASSERT_EQUAL_STRING("text/html", header(page.headers, "content-type").c_str());
    TEST_ASSERT_EQUAL_STRING("text/javascript; charset=utf-8", header(js.headers, "content-type").c_str());
  }
}

// CUM-173: a tunneled body over the relay's buffer is a 5xx. The device's bodies are the packed ones.
static void test_the_packed_bodies_fit_the_relay() {
  for (const EnginePage& p : pages())
    for (auto route : {p.sendPage, p.sendScript}) {
      const Answer a = ask(route, 1436, 1460);
      TEST_ASSERT_EQUAL_UINT32((uint32_t)a.packed, (uint32_t)g_admitted);   // the admission judges what is really sent
      TEST_ASSERT_LESS_OR_EQUAL_UINT32(nimbus::cloud::kLoopbackMaxRespBody - nimbus::cloud::kLoopbackRespHeadroom,
                                       (uint32_t)a.packed);
      TEST_ASSERT_LESS_THAN_UINT32_MESSAGE((uint32_t)a.body.size() / 2, (uint32_t)a.packed, "stored, not packed");
    }
}

static void test_a_busy_device_sends_no_page() {
  g_busy = true;
  for (const EnginePage& p : pages())
    for (auto route : {p.sendPage, p.sendScript}) {
      AsyncWebServerRequest r;
      route(&r);
      TEST_ASSERT_NULL(r.sent.get());   // admit() answered the busy page itself
    }
}

static void test_the_logo() {
  for (const EnginePage& p : pages()) {
    const Answer a = ask(p.logo, 1436, 1460);
    expectSame(UI_LOGO_SVG, a.body, "GET /logo.svg");
    TEST_ASSERT_EQUAL_STRING("gzip", header(a.headers, "content-encoding").c_str());
    TEST_ASSERT_EQUAL_STRING("max-age=86400", header(a.headers, "cache-control").c_str());
    TEST_ASSERT_EQUAL_STRING("image/svg+xml", header(a.headers, "content-type").c_str());
  }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_both_bodies_of_both_engines_are_the_compiled_page);
  RUN_TEST(test_the_engine_2_page_is_the_blessed_snapshot);
  RUN_TEST(test_the_two_engines_have_their_own_page);
  RUN_TEST(test_the_heads_say_gzip_and_keep_the_cache_rules);
  RUN_TEST(test_the_packed_bodies_fit_the_relay);
  RUN_TEST(test_a_busy_device_sends_no_page);
  RUN_TEST(test_the_logo);
  return UNITY_END();
}

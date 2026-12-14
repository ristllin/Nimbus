// Host tests for nimbus::fault - the runtime capability-fault registry that the
// resilience suite uses to drive degraded paths on demand (see lib/core/src/fault.cpp).
// The DEGRADED LOGIC each fault gates (VDB cap/eviction, corrupt-blob tolerance) is
// covered in test_orch_vector; here we pin the registry mechanics themselves.
#include <unity.h>

#include <algorithm>

#include <cstdio>
#include <string>
#include <vector>

#include "nimbus/fault.h"

using namespace nimbus::fault;

void setUp() { clearAll(); }
void tearDown() { clearAll(); }

static void test_default_all_clear() {
  TEST_ASSERT_EQUAL_UINT16(0, mask());
  for (uint8_t i = 0; i < COUNT; i++) TEST_ASSERT_FALSE(active(Cap(i)));
}

static void test_set_and_clear_single() {
  set(MIC, true);
  TEST_ASSERT_TRUE(active(MIC));
  TEST_ASSERT_FALSE(active(SPEAKER));                 // isolation: only MIC set
  TEST_ASSERT_EQUAL_UINT16(uint16_t(1) << MIC, mask());
  set(MIC, false);
  TEST_ASSERT_FALSE(active(MIC));
  TEST_ASSERT_EQUAL_UINT16(0, mask());
}

static void test_independent_bits() {
  set(SD, true);
  set(SCREEN, true);
  TEST_ASSERT_TRUE(active(SD));
  TEST_ASSERT_TRUE(active(SCREEN));
  TEST_ASSERT_FALSE(active(LED));
  TEST_ASSERT_EQUAL_UINT16((uint16_t(1) << SD) | (uint16_t(1) << SCREEN), mask());
  set(SD, false);
  TEST_ASSERT_FALSE(active(SD));
  TEST_ASSERT_TRUE(active(SCREEN));                   // clearing one leaves the other
}

static void test_clear_all() {
  set(SD, true);
  set(MEMORY, true);
  set(LED, true);
  clearAll();
  TEST_ASSERT_EQUAL_UINT16(0, mask());
  for (uint8_t i = 0; i < COUNT; i++) TEST_ASSERT_FALSE(active(Cap(i)));
  // Property: whatever subset is injected, clearAll leaves nothing behind.
  for (uint32_t subset = 1; subset < (1u << COUNT); subset += 37) {
    for (uint8_t i = 0; i < COUNT; i++) set(Cap(i), (subset >> i) & 1u);
    clearAll();
    TEST_ASSERT_EQUAL_UINT16(0, mask());
  }
}

// The unit L runner found FAULT clear leaving embed_fail on: that fault lived in a flag
// of the memory subsystem, outside this registry. It is a registry cap now.
static void test_embed_fail_is_a_registry_fault_that_clear_all_ends() {
  Cap c = SD;
  TEST_ASSERT_TRUE(parse("embed_fail", c));
  TEST_ASSERT_EQUAL(EMBED_FAIL, c);
  set(EMBED_FAIL, true);
  set(PROVIDER, true);
  TEST_ASSERT_TRUE(active(EMBED_FAIL));
  clearAll();
  TEST_ASSERT_FALSE(active(EMBED_FAIL));
  TEST_ASSERT_EQUAL_UINT16(0, mask());
}

// ---- the console's FAULT verbs (class guard over src/test_console.cpp) ------------
static std::string readSource(const char* path) {
  FILE* f = std::fopen(path, "rb");
  TEST_ASSERT_NOT_NULL_MESSAGE(f, path);
  std::string out;
  char buf[4096];
  size_t n;
  while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
  std::fclose(f);
  return out;
}

static std::string sliceBetween(const std::string& s, const std::string& from, const std::string& to) {
  const size_t a = s.find(from);
  TEST_ASSERT_TRUE_MESSAGE(a != std::string::npos, from.c_str());
  const size_t b = s.find(to, a + from.size());
  TEST_ASSERT_TRUE_MESSAGE(b != std::string::npos, to.c_str());
  return s.substr(a, b - a);
}

// Every "FAULT <name> ..." form the console parses before the registry lookup either
// names a registry cap (so FAULT clear's clearAll ends it) or is a resource the clear
// branch itself releases. A new verb with a flag of its own fails here until it is one
// or the other - FAULT clear can never again leave a fault on.
static void test_every_console_fault_verb_is_ended_by_fault_clear() {
  const std::string src = readSource("src/test_console.cpp");
  const std::string block = sliceBetween(src, "if (line.startsWith(\"FAULT \")) {", "if (line == \"RENDER?\")");
  const std::string clear = sliceBetween(block, "if (rest == \"clear\"", "return;");
  TEST_ASSERT_TRUE(clear.find("nimbus::fault::clearAll()") != std::string::npos);
  struct Released { const char* verb; const char* release; };
  static const Released kSelfHeld[] = {{"sram_ballast", "faultSramBallast(0)"},
                                       {"scratch_fail", "s_h.scratchFail(false)"},
                                       {"sd wedge", "nimbus::cardrec::setWedge(false, false, 0)"},
                                       {"sd on boot", "setSdHeldAtBoot(false)"},
                                       {"sd mbr", "nimbus::carddiag::setSector0Fail(nimbus::carddiag::Sector0Fail::Off)"}};
  std::vector<std::string> verbs;
  const std::string open = "rest.startsWith(\"";
  for (size_t i = block.find(open); i != std::string::npos; i = block.find(open, i + 1)) {
    const size_t a = i + open.size();
    verbs.push_back(block.substr(a, block.find('"', a) - a));
  }
  TEST_ASSERT_TRUE(verbs.size() >= 2);
  // E2-Z63: the card held from boot is a console verb (test images): FAULT clear ends it, FAULT sd off too.
  TEST_ASSERT_TRUE_MESSAGE(std::find(verbs.begin(), verbs.end(), "sd on boot") != verbs.end(), "FAULT sd on boot");
  const std::string sdOff = sliceBetween(block, "if (c == nimbus::fault::SD) {", "agent::memory::applyConfig();");
  TEST_ASSERT_TRUE_MESSAGE(sdOff.find("if (!on) setSdHeldAtBoot(false);") != std::string::npos, "FAULT sd off");
  for (const std::string& v : verbs) {
    Cap c = SD;
    bool ended = parse(v.c_str(), c);
    for (const Released& r : kSelfHeld)
      if (v == r.verb) ended = clear.find(r.release) != std::string::npos;
    TEST_ASSERT_TRUE_MESSAGE(ended, v.c_str());
  }
}

static void test_idempotent_set() {
  set(MEMORY, true);
  set(MEMORY, true);                                  // double-set is idempotent
  TEST_ASSERT_EQUAL_UINT16(uint16_t(1) << MEMORY, mask());
  set(MEMORY, false);
  set(MEMORY, false);                                 // double-clear is safe
  TEST_ASSERT_EQUAL_UINT16(0, mask());
}

static void test_parse_roundtrip() {
  Cap c;
  for (uint8_t i = 0; i < COUNT; i++) {
    TEST_ASSERT_TRUE(parse(name(Cap(i)), c));
    TEST_ASSERT_EQUAL_UINT8(i, (uint8_t)c);
  }
}

static void test_parse_case_insensitive() {
  Cap c;
  TEST_ASSERT_TRUE(parse("SD", c));       TEST_ASSERT_EQUAL(SD, c);
  TEST_ASSERT_TRUE(parse("Memory", c));   TEST_ASSERT_EQUAL(MEMORY, c);
  TEST_ASSERT_TRUE(parse("SPEAKER", c));  TEST_ASSERT_EQUAL(SPEAKER, c);
}

// sd_io is a DISTINCT capability from sd: injecting one must not set the other
// (sd = absent -> tier caps; sd_io = present-but-writes-fail -> demote path).
static void test_sd_io_distinct_from_sd() {
  clearAll();
  Cap c;
  TEST_ASSERT_TRUE(parse("sd_io", c));   TEST_ASSERT_EQUAL(SD_IO, c);
  set(SD_IO, true);
  TEST_ASSERT_TRUE(active(SD_IO));
  TEST_ASSERT_FALSE(active(SD));         // isolated: sd stays clear
  set(SD, true);
  TEST_ASSERT_TRUE(active(SD) && active(SD_IO));
  set(SD_IO, false);
  TEST_ASSERT_TRUE(active(SD) && !active(SD_IO));
  clearAll();
}

static void test_parse_rejects_unknown() {
  Cap c = SD;
  TEST_ASSERT_FALSE(parse("wifi", c));
  TEST_ASSERT_FALSE(parse("", c));
  TEST_ASSERT_FALSE(parse(nullptr, c));
  TEST_ASSERT_FALSE(parse("sdd", c));     // a valid name plus extra chars must not match
  TEST_ASSERT_FALSE(parse("s", c));       // a strict prefix must not match
}

static void test_out_of_range_cap_is_safe() {
  set(COUNT, true);                        // out of range -> no-op, no OOB write
  TEST_ASSERT_EQUAL_UINT16(0, mask());
  TEST_ASSERT_FALSE(active(COUNT));
}

// The PROVIDER fault's host list, as the class: EVERY direct LLM API host the
// device can dial is cut (the fixed three plus both Z.ai bases, probed or
// not), and no other host is (Telegram, the relay, Tavily and the router
// must stay up so a failure path's owner-visible alerts still deliver). Bench
// D01 (v5-28813029): the dream leg armed FAULT provider and expected the
// night to fail, but Z.ai was missing from the seam, the dream failed over
// and ran - a stale list breaks every "all providers out" leg the same way.
static void test_provider_outage_cuts_every_llm_host_and_no_other() {
  // The fixed LLM API hosts, whatever Z.ai base is probed.
  for (const char* h : {"api.openai.com", "api.anthropic.com", "api.mistral.ai"}) {
    TEST_ASSERT_TRUE_MESSAGE(providerOutageHost(h, ""), h);
    TEST_ASSERT_TRUE_MESSAGE(providerOutageHost(h, "api.z.ai"), h);
  }
  // Z.ai is a first-class provider (lane MG): both bases are cut, PINNED OR
  // NOT. The device dials api.z.ai with the base unpinned (the adapter and
  // the head's customBase fall back to ZAI_HOST_PRIMARY when zaiBase() is
  // "", and the inline verify returns the primary without pinning), so an
  // unpinned base must not open a hole in the outage (independent-review
  // finding on the D01 fix: the dream would fail over and run again).
  TEST_ASSERT_TRUE(providerOutageHost("api.z.ai", ""));
  TEST_ASSERT_TRUE(providerOutageHost("open.bigmodel.cn", ""));
  TEST_ASSERT_TRUE(providerOutageHost("api.z.ai", "api.z.ai"));
  TEST_ASSERT_TRUE(providerOutageHost("open.bigmodel.cn", "open.bigmodel.cn"));
  TEST_ASSERT_FALSE(providerOutageHost("", ""));
  // Every host the failure path's alerts ride stays reachable.
  for (const char* h : {"api.telegram.org", "api.tavily.com", "app.cumulo-nimbus.ai",
                        "relay.cumulo-nimbus.ai", ""}) {
    TEST_ASSERT_FALSE_MESSAGE(providerOutageHost(h, "api.z.ai"), h);
  }
  // Null safety on the base: a null base is an unpinned base, so the fixed
  // hosts (api.z.ai included) are still cut; only a null HOST is never a cut.
  TEST_ASSERT_FALSE(providerOutageHost(nullptr, "api.z.ai"));
  TEST_ASSERT_TRUE(providerOutageHost("api.z.ai", nullptr));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_default_all_clear);
  RUN_TEST(test_set_and_clear_single);
  RUN_TEST(test_independent_bits);
  RUN_TEST(test_clear_all);
  RUN_TEST(test_embed_fail_is_a_registry_fault_that_clear_all_ends);
  RUN_TEST(test_every_console_fault_verb_is_ended_by_fault_clear);
  RUN_TEST(test_idempotent_set);
  RUN_TEST(test_parse_roundtrip);
  RUN_TEST(test_parse_case_insensitive);
  RUN_TEST(test_sd_io_distinct_from_sd);
  RUN_TEST(test_parse_rejects_unknown);
  RUN_TEST(test_out_of_range_cap_is_safe);
  RUN_TEST(test_provider_outage_cuts_every_llm_host_and_no_other);
  return UNITY_END();
}

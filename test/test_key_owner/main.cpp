// Lane E2-Z74: which key is on the device, and whose it is (nimbus/orch/key_owner.h).
// The page sees at most the last four characters of a key, none for a short key; the owner
// facts come only from the documented response headers (Anthropic's organization and
// workspace ids, OpenAI's organization), are tied to the key they were heard with, and a
// missing or malformed header keeps nothing. Every key here is made up and split so it does
// not read as a real one.
#include <unity.h>

#include <ArduinoJson.h>

#include <string>
#include <utility>
#include <vector>

#include "nimbus/orch/key_owner.h"

using namespace nimbus::orch::keyowner;

using Headers = std::vector<std::pair<std::string, std::string>>;

static const std::string kKeyA = std::string("made") + "-up-" + "key-0000" + "wxyz";   // 20 chars
static const std::string kKeyB = std::string("other") + "-made-" + "up-" + "4321";
static const std::string kShort = std::string("short") + "-key1";                     // 10 chars

void setUp() { forgetAll(); }
void tearDown() {}

static void line(const std::string& host, const Headers& req, const std::string& l) {
  noteResponseHeader(host, req, l.c_str(), l.size());
}

static void test_tail_is_the_last_four() {
  TEST_ASSERT_EQUAL_STRING("wxyz", keyTail(kKeyA).c_str());
  TEST_ASSERT_EQUAL_STRING("4321", keyTail(kKeyB).c_str());
  TEST_ASSERT_EQUAL_UINT(4, keyTail(kKeyA).size());
}

static void test_short_key_shows_no_characters() {
  TEST_ASSERT_TRUE(keyTail(kShort).empty());
  TEST_ASSERT_TRUE(keyTail(std::string(11, 'k')).empty());
  TEST_ASSERT_EQUAL_STRING("kkkk", keyTail(std::string(12, 'k')).c_str());
  TEST_ASSERT_TRUE(keyTail("").empty());
}

static void test_tail_with_odd_bytes_shows_nothing() {
  TEST_ASSERT_TRUE(keyTail(std::string(12, 'k') + "ab\ncd").empty());
  TEST_ASSERT_TRUE(keyTail(std::string(12, 'k') + "a\x01" "cd").empty());
  TEST_ASSERT_TRUE(keyTail(std::string(12, 'k') + "a cd").empty());
}

static void test_state_fields_carry_only_the_tail() {
  JsonDocument d;
  keyFacts(d["p"].to<JsonObject>(), "openai", kKeyA);
  keyFacts(d["s"].to<JsonObject>(), "openai", kShort);
  keyFacts(d["n"].to<JsonObject>(), nullptr, "");
  std::string out;
  serializeJson(d, out);
  TEST_ASSERT_EQUAL_STRING("{\"p\":{\"keyTail\":\"wxyz\"},\"s\":{},\"n\":{}}", out.c_str());
  TEST_ASSERT_TRUE(out.find(kKeyA.substr(0, 8)) == std::string::npos);
}

static void test_anthropic_headers_are_kept() {
  const Headers req = {{"x-api-key", kKeyA}, {"anthropic-version", "2023-06-01"}};
  line("api.anthropic.com", req, "anthropic-organization-id: 0d0e7a3b-0000-4c7e-9a51-3f6f2f7c1b9e");
  line("api.anthropic.com", req, "Anthropic-Workspace-Id:  wrkspc_01AbCdEfGh  ");
  const Owner o = heard("anthropic", keyPrint(kKeyA));
  TEST_ASSERT_EQUAL_STRING("0d0e7a3b-0000-4c7e-9a51-3f6f2f7c1b9e", o.org.c_str());
  TEST_ASSERT_EQUAL_STRING("wrkspc_01AbCdEfGh", o.workspace.c_str());
  JsonDocument d;
  keyFacts(d.to<JsonObject>(), "anthropic", kKeyA);
  TEST_ASSERT_EQUAL_STRING("wrkspc_01AbCdEfGh", d["keyWs"] | "");
  TEST_ASSERT_EQUAL_STRING("0d0e7a3b-0000-4c7e-9a51-3f6f2f7c1b9e", d["keyOrg"] | "");
}

static void test_openai_organization_is_kept_from_a_bearer_key() {
  const Headers req = {{"Authorization", "Bearer " + kKeyB}};
  line("api.openai.com", req, "openai-organization: org-madeup123");
  line("api.openai.com", req, "openai-project: proj_x");   // not a documented response header
  const Owner o = heard("openai", keyPrint(kKeyB));
  TEST_ASSERT_EQUAL_STRING("org-madeup123", o.org.c_str());
  TEST_ASSERT_TRUE(o.workspace.empty());
}

static void test_missing_header_keeps_nothing() {
  const Headers req = {{"x-api-key", kKeyA}};
  line("api.anthropic.com", req, "request-id: req_0001");
  line("api.anthropic.com", req, "content-type: application/json");
  TEST_ASSERT_TRUE(heard("anthropic", keyPrint(kKeyA)).empty());
  JsonDocument d;
  keyFacts(d.to<JsonObject>(), "anthropic", kKeyA);
  TEST_ASSERT_FALSE(d["keyOrg"].is<const char*>());
  TEST_ASSERT_FALSE(d["keyWs"].is<const char*>());
}

static void test_malformed_header_keeps_nothing() {
  const Headers req = {{"x-api-key", kKeyA}};
  line("api.anthropic.com", req, "anthropic-organization-id:");
  line("api.anthropic.com", req, "anthropic-organization-id:    ");
  line("api.anthropic.com", req, "anthropic-workspace-id: " + std::string(65, 'w'));
  line("api.anthropic.com", req, "anthropic-workspace-id: wrk\x01spc");
  line("api.anthropic.com", req, "anthropic-workspace-id: wrk\xc3\xa9");
  line("api.anthropic.com", req, "anthropic-organization-id 0d0e");   // no colon
  TEST_ASSERT_TRUE(heard("anthropic", keyPrint(kKeyA)).empty());
}

static void test_other_hosts_and_other_providers_headers_are_ignored() {
  const Headers req = {{"Authorization", "Bearer " + kKeyA}};
  line("app.cumulo-nimbus.ai", req, "anthropic-organization-id: org-forwarded");
  line("api.mistral.ai", req, "openai-organization: org-x");
  line("api.openai.com", req, "anthropic-workspace-id: wrkspc_wrong");   // OpenAI's answer, Anthropic's name
  TEST_ASSERT_TRUE(heard("anthropic", keyPrint(kKeyA)).empty());
  TEST_ASSERT_TRUE(heard("openai", keyPrint(kKeyA)).empty());
  TEST_ASSERT_TRUE(heard("mistral", keyPrint(kKeyA)).empty());
}

static void test_a_replaced_key_shows_nothing_until_its_own_answer() {
  line("api.openai.com", {{"Authorization", "Bearer " + kKeyA}}, "openai-organization: org-first");
  TEST_ASSERT_TRUE(heard("openai", keyPrint(kKeyB)).empty());   // the new key: not heard yet
  line("api.openai.com", {{"Authorization", "Bearer " + kKeyB}}, "openai-organization: org-second");
  TEST_ASSERT_EQUAL_STRING("org-second", heard("openai", keyPrint(kKeyB)).org.c_str());
  TEST_ASSERT_TRUE(heard("openai", keyPrint(kKeyA)).empty());   // only the latest key is kept
}

static void test_request_without_a_key_keeps_nothing() {
  line("api.openai.com", {{"Content-Type", "application/json"}}, "openai-organization: org-x");
  line("api.openai.com", {{"Authorization", "Basic abc"}}, "openai-organization: org-x");
  TEST_ASSERT_EQUAL_UINT64(0, requestKeyPrint({}));
  TEST_ASSERT_TRUE(heard("openai", 0).empty());
}

static void test_verify_path_by_print() {
  const std::string l = "anthropic-workspace-id: wrkspc_verify";
  noteHeaderLine("api.anthropic.com", keyPrint(kKeyB), l.c_str(), l.size());
  TEST_ASSERT_EQUAL_STRING("wrkspc_verify", heard("anthropic", keyPrint(kKeyB)).workspace.c_str());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_tail_is_the_last_four);
  RUN_TEST(test_short_key_shows_no_characters);
  RUN_TEST(test_tail_with_odd_bytes_shows_nothing);
  RUN_TEST(test_state_fields_carry_only_the_tail);
  RUN_TEST(test_anthropic_headers_are_kept);
  RUN_TEST(test_openai_organization_is_kept_from_a_bearer_key);
  RUN_TEST(test_missing_header_keeps_nothing);
  RUN_TEST(test_malformed_header_keeps_nothing);
  RUN_TEST(test_other_hosts_and_other_providers_headers_are_ignored);
  RUN_TEST(test_a_replaced_key_shows_nothing_until_its_own_answer);
  RUN_TEST(test_request_without_a_key_keeps_nothing);
  RUN_TEST(test_verify_path_by_print);
  return UNITY_END();
}

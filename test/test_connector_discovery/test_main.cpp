#include <unity.h>

#include <map>
#include <string>
#include <vector>

#include "nimbus/orch/connector_discovery.h"
#include "nimbus/orch/connector_registry.h"
#include "nimbus/orch/connectors_wire.h"

// Lane E2-C1: connectors DISCOVERED from a Mistral key (ruling 152 items 3, 4, 5, 7, 11).
// Every fixture is made up; its shape follows Mistral's answers as recorded on 12 Dec 2026
// (field names only: items[] with name, id, protocol, visibility, locale.name.en and a large
// tools[] on some items; pagination.next_cursor; credentials[] with name, title, scope,
// is_default, status{}; a tools answer that is a bare array whose items carry
// annotations.readOnlyHint).

using namespace nimbus::orch;

void setUp() {}
void tearDown() {}

// ---- a fake provider: path -> (status, body) ------------------------------------------------
struct FakeMistral {
  std::map<std::string, std::pair<int, std::string>> answers;
  std::vector<std::string> asked;
  // Feed in `chunk`-byte pieces (the device reads in small pieces).
  DiscoveryJob::Step serve(DiscoveryJob& job, size_t chunk = 7, uint64_t now = 1000) {
    std::string path;
    if (!job.next(path)) return DiscoveryJob::Step::Done;
    asked.push_back(path);
    auto it = answers.find(path);
    const int status = it == answers.end() ? 404 : it->second.first;
    const std::string body = it == answers.end() ? std::string("{\"detail\":\"Not Found\"}") : it->second.second;
    job.begin();
    for (size_t i = 0; i < body.size(); i += chunk) job.feed(body.data() + i, std::min(chunk, body.size() - i));
    return job.finish(status, true, now);
  }
  int runToEnd(DiscoveryJob& job, size_t chunk = 7) {
    int n = 0;
    while (job.running() && n < 500) {
      serve(job, chunk);
      ++n;
    }
    return n;
  }
};

static std::string item(const std::string& name, const std::string& display, int bigTools = 0) {
  std::string tools = "[";
  for (int i = 0; i < bigTools; ++i) {
    if (i) tools += ",";
    tools += "{\"name\":\"t" + std::to_string(i) + "\",\"description\":\"" + std::string(900, 'x') +
             "\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"q\":{\"type\":\"string\"}}}}";
  }
  tools += "]";
  return "{\"id\":\"00000000-0000-0000-0000-" + std::string(12 - std::min<size_t>(12, name.size()), '0') +
         name.substr(0, 12) + "\",\"name\":\"" + name +
         "\",\"title\":null,\"description\":\"A \\\"quoted\\\" made-up connector\",\"owner_type\":\"system\","
         "\"visibility\":\"shared_global\",\"locale\":{\"name\":{\"en\":\"" + display +
         "\"},\"description\":{\"en\":\"x\"},\"usage_sentence\":{}},\"supported_auth_methods\":[{\"method_type\":"
         "\"oauth2\",\"headers\":[],\"global_headers\":{},\"has_default_credentials\":true}],"
         "\"connection_credentials\":null,\"is_authenticated\":false,\"tools\":" + tools +
         ",\"is_custom\":true,\"protocol\":\"mcp\"}";
}

static std::string page(const std::vector<std::string>& items, const std::string& next) {
  std::string s = "{\"items\":[";
  for (size_t i = 0; i < items.size(); ++i) s += (i ? "," : "") + items[i];
  s += "],\"pagination\":{\"next_cursor\":" + (next.empty() ? std::string("null") : "\"" + next + "\"") +
       ",\"page_size\":4}}";
  return s;
}

static std::string creds(const std::vector<std::string>& rows) {
  std::string s = "{\"credentials\":[";
  for (size_t i = 0; i < rows.size(); ++i) s += (i ? "," : "") + rows[i];
  return s + "],\"connector_preset_credentials_for_auth\":[]}";
}

static std::string cred(const std::string& name, const std::string& title, bool def, const char* scope = "user") {
  return "{\"name\":\"" + name + "\",\"title\":" + (title.empty() ? std::string("null") : "\"" + title + "\"") +
         ",\"authentication_type\":\"oauth2\",\"scope\":\"" + scope +
         "\",\"status\":{\"status_type\":\"valid\",\"last_checked_at\":\"2026-01-01T00:00:00Z\","
         "\"error_http_code\":null,\"error_message\":null},\"is_default\":" + (def ? "true" : "false") +
         ",\"creator_id\":\"made-up\"}";
}

static const char* kEmptyCreds = "{\"credentials\":[],\"connector_preset_credentials_for_auth\":[]}";

// Six made-up connectors over two pages; mail and cal hold accounts.
static FakeMistral sixConnectors() {
  FakeMistral f;
  f.answers["/v1/connectors?page_size=4"] = {200, page({item("alpha", "Alpha"), item("mail", "Mail", 40),
                                                         item("beta", "Beta"), item("cal", "Calendar")},
                                                        "Y3Vyc29yLTE=")};
  f.answers["/v1/connectors?page_size=4&cursor=Y3Vyc29yLTE%3D"] = {200, page({item("gamma", "Gamma"),
                                                                              item("delta", "Delta")}, "")};
  for (const char* n : {"alpha", "mail", "beta", "cal", "gamma", "delta"})
    for (const char* s : {"user", "workspace", "organization"})
      f.answers[std::string("/v1/connectors/") + n + "/" + s + "/credentials"] = {200, kEmptyCreds};
  f.answers["/v1/connectors/mail/user/credentials"] = {200, creds({cred("mail_cred1", "person@example.test", true)})};
  f.answers["/v1/connectors/cal/user/credentials"] = {
      200, creds({cred("cal_cred1", "My personal calendar", true), cred("cal-work", "work cal", false)})};
  f.answers["/v1/connectors/cal/workspace/credentials"] = {
      200, creds({cred("cal_team", "", false, "workspace")})};
  return f;
}

// ---- the scanner -----------------------------------------------------------------------------
static void test_scan_reports_the_same_values_whatever_the_chunking() {
  const std::string body = "{\"a\":{\"b\":[1,\"x\\n\\u00e9\\\"\",true,null]},\"c\":\"d\"}";
  for (size_t chunk : {1u, 2u, 5u, 1000u}) {
    struct Seen : JsonScan::Sink {
      std::vector<std::string> v;
      void onValue(const JsonScan& sc, const std::string& k, const std::string& t, bool isStr, bool) override {
        v.push_back(std::to_string(sc.depth()) + ":" + sc.frame(sc.depth() - 1).key + ":" + k + "=" + t +
                    (isStr ? "s" : "l"));
      }
      void onClose(const JsonScan&) override {}
    } sink;
    std::vector<std::string>& seen = sink.v;
    JsonScan s(sink);
    for (size_t i = 0; i < body.size(); i += chunk) s.feed(body.data() + i, std::min(chunk, body.size() - i));
    TEST_ASSERT_TRUE(s.done());
    TEST_ASSERT_FALSE(s.failed());
    TEST_ASSERT_EQUAL(5, (int)seen.size());
    TEST_ASSERT_EQUAL_STRING("3:b:=1l", seen[0].c_str());
    TEST_ASSERT_EQUAL_STRING("3:b:=x\n\xc3\xa9\"s", seen[1].c_str());
    TEST_ASSERT_EQUAL_STRING("3:b:=nulll", seen[3].c_str());
    TEST_ASSERT_EQUAL_STRING("1::c=ds", seen[4].c_str());
  }
}

static void test_scan_marks_broken_input_failed() {
  struct None : JsonScan::Sink {
    void onValue(const JsonScan&, const std::string&, const std::string&, bool, bool) override {}
    void onClose(const JsonScan&) override {}
  } sink;
  JsonScan s(sink);
  s.feed("{\"a\":]", 6);
  TEST_ASSERT_TRUE(s.failed());
}

static void test_http_answer_splits_status_and_body_across_chunks() {
  std::string body;
  HttpAnswer a([&](const char* p, size_t n) { body.append(p, n); });
  const std::string raw = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n\r\n{\"items\":[]}";
  for (size_t i = 0; i < raw.size(); i += 3) a.feed(raw.data() + i, std::min<size_t>(3, raw.size() - i));
  TEST_ASSERT_EQUAL(200, a.status());
  TEST_ASSERT_EQUAL_STRING("{\"items\":[]}", body.c_str());
}

// ---- the sweep -------------------------------------------------------------------------------
static void test_a_full_sweep_pages_the_list_by_cursor_then_reads_three_scopes_each() {
  FakeMistral f = sixConnectors();
  ConnectorRegistry reg;
  DiscoveryJob job(reg);
  job.start();
  const int requests = f.runToEnd(job);
  TEST_ASSERT_EQUAL(2 + 6 * 3, requests);   // 2 list pages + 3 scopes for each of 6
  TEST_ASSERT_EQUAL_STRING("/v1/connectors?page_size=4", f.asked[0].c_str());
  TEST_ASSERT_EQUAL_STRING("/v1/connectors?page_size=4&cursor=Y3Vyc29yLTE%3D", f.asked[1].c_str());
  TEST_ASSERT_EQUAL_STRING("/v1/connectors/alpha/user/credentials", f.asked[2].c_str());
  TEST_ASSERT_EQUAL_STRING("/v1/connectors/alpha/workspace/credentials", f.asked[3].c_str());
  TEST_ASSERT_EQUAL_STRING("/v1/connectors/alpha/organization/credentials", f.asked[4].c_str());
  // No tools request in the sweep.
  for (const auto& p : f.asked) TEST_ASSERT_NULL(strstr(p.c_str(), "/tools"));
  TEST_ASSERT_EQUAL(6, (int)reg.connectors.size());
  TEST_ASSERT_EQUAL(6, (int)reg.checkedCount());
  TEST_ASSERT_EQUAL(2, (int)reg.connectedCount());
  TEST_ASSERT_EQUAL(4, (int)reg.accountCount());
  TEST_ASSERT_EQUAL_UINT64(1000, reg.refreshed);
  TEST_ASSERT_TRUE(reg.phase == SweepPhase::Idle);
  const DiscoveredConnector* cal = reg.find("cal");
  TEST_ASSERT_NOT_NULL(cal);
  TEST_ASSERT_EQUAL_STRING("Calendar", cal->title.c_str());
  TEST_ASSERT_EQUAL_STRING("mcp", cal->protocol.c_str());
  TEST_ASSERT_EQUAL_STRING("shared_global", cal->visibility.c_str());
  TEST_ASSERT_EQUAL(-1, cal->tools);   // not fetched in the sweep
  TEST_ASSERT_EQUAL(3, (int)cal->accounts.size());
  TEST_ASSERT_EQUAL_STRING("cal_cred1", cal->accounts[0].cred.c_str());
  TEST_ASSERT_TRUE(cal->accounts[0].isDefault);
  TEST_ASSERT_EQUAL('u', cal->accounts[0].scope);
  TEST_ASSERT_EQUAL_STRING("work cal", cal->accounts[1].title.c_str());
  TEST_ASSERT_FALSE(cal->accounts[1].isDefault);
  TEST_ASSERT_EQUAL('w', cal->accounts[2].scope);
  TEST_ASSERT_TRUE(cal->accounts[0].state == AccountState::NotChecked);
  // The item with a 40-tool inline list parsed like the rest.
  TEST_ASSERT_EQUAL_STRING("Mail", reg.find("mail")->title.c_str());
}

static void test_a_turn_mid_answer_resumes_the_same_request_without_spending_a_try() {
  FakeMistral f = sixConnectors();
  ConnectorRegistry reg;
  DiscoveryJob job(reg);
  job.start();
  f.serve(job);
  f.serve(job);   // the list is in; credentials next
  std::string before;
  TEST_ASSERT_TRUE(job.next(before));
  for (int i = 0; i < 10; ++i) {   // a busy device: ten turns each cut the answer short
    job.begin();
    job.feed("{\"credentials\":[", 16);
    TEST_ASSERT_TRUE(job.finish(kYielded, false, 1000) == DiscoveryJob::Step::Retry);
  }
  std::string after;
  TEST_ASSERT_TRUE(job.next(after));
  TEST_ASSERT_EQUAL_STRING(before.c_str(), after.c_str());
  TEST_ASSERT_EQUAL(0, job.failures());
  TEST_ASSERT_EQUAL(18, f.runToEnd(job));   // nothing read again
  TEST_ASSERT_EQUAL(6, (int)reg.checkedCount());
}

static void test_failures_retry_then_stop_with_a_reason_and_a_refused_key_stops_at_once() {
  {
    FakeMistral f = sixConnectors();
    f.answers["/v1/connectors?page_size=4"] = {503, "{}"};
    ConnectorRegistry reg;
    DiscoveryJob job(reg);
    job.start();
    TEST_ASSERT_TRUE(f.serve(job) == DiscoveryJob::Step::Retry);
    TEST_ASSERT_TRUE(f.serve(job) == DiscoveryJob::Step::Retry);
    TEST_ASSERT_TRUE(f.serve(job) == DiscoveryJob::Step::Stopped);
    TEST_ASSERT_FALSE(job.running());
    TEST_ASSERT_EQUAL_STRING("no answer", reg.stopped.c_str());
  }
  {
    FakeMistral f = sixConnectors();
    f.answers["/v1/connectors?page_size=4"] = {401, "{\"detail\":\"Unauthorized\"}"};
    ConnectorRegistry reg;
    DiscoveryJob job(reg);
    job.start();
    TEST_ASSERT_TRUE(f.serve(job) == DiscoveryJob::Step::Stopped);
    TEST_ASSERT_EQUAL_STRING("key refused", reg.stopped.c_str());
  }
  {   // a body that is not the expected shape is not "no connectors"
    FakeMistral f = sixConnectors();
    f.answers["/v1/connectors?page_size=4"] = {200, "<html>gateway</html>"};
    ConnectorRegistry reg;
    DiscoveryJob job(reg);
    job.start();
    TEST_ASSERT_TRUE(f.serve(job) == DiscoveryJob::Step::Retry);
    TEST_ASSERT_TRUE(reg.connectors.empty());
  }
}

static void test_a_second_sweep_keeps_the_last_answer_visible_and_drops_a_removed_account() {
  FakeMistral f = sixConnectors();
  ConnectorRegistry reg;
  DiscoveryJob job(reg);
  job.start();
  f.runToEnd(job);
  reg.find("cal");
  // The owner removes the work calendar in Mistral; the next sweep runs.
  f.answers["/v1/connectors/cal/user/credentials"] = {200, creds({cred("cal_cred1", "My personal calendar", true)})};
  job.start();
  f.serve(job);   // first list page: the old registry is still what the page shows
  TEST_ASSERT_EQUAL(6, (int)reg.connectors.size());
  TEST_ASSERT_EQUAL(3, (int)reg.find("cal")->accounts.size());
  f.serve(job);   // the list is complete: every connector waits for its accounts again
  TEST_ASSERT_EQUAL(0, (int)reg.checkedCount());
  TEST_ASSERT_EQUAL(6, (int)reg.connectors.size());
  f.runToEnd(job);
  TEST_ASSERT_EQUAL(2, (int)reg.find("cal")->accounts.size());
}

static void test_tools_are_read_only_when_asked_and_count_the_read_only_marking() {
  FakeMistral f = sixConnectors();
  ConnectorRegistry reg;
  DiscoveryJob job(reg);
  job.start();
  f.runToEnd(job);
  f.answers["/v1/connectors/mail/tools"] = {
      200,
      "[{\"name\":\"read_it\",\"title\":\"R\",\"inputSchema\":{\"type\":\"object\"},\"annotations\":{\"readOnlyHint\":"
      "true,\"destructiveHint\":false}},{\"name\":\"send_it\",\"annotations\":{\"readOnlyHint\":false,"
      "\"destructiveHint\":false,\"openWorldHint\":true}},{\"name\":\"bare\"}]"};
  job.askTools("mail");
  TEST_ASSERT_TRUE(job.running());
  f.serve(job);
  TEST_ASSERT_EQUAL_STRING("/v1/connectors/mail/tools", f.asked.back().c_str());
  TEST_ASSERT_EQUAL(3, reg.find("mail")->tools);
  TEST_ASSERT_EQUAL(1, reg.find("mail")->readOnly);
  TEST_ASSERT_FALSE(job.running());
}

// ---- the registry ------------------------------------------------------------------------------
static void test_the_registry_is_bound_to_its_key_and_resumes_after_a_restart() {
  FakeMistral f = sixConnectors();
  ConnectorRegistry reg;
  reg.keyTag = "tagA";
  DiscoveryJob job(reg);
  job.start();
  for (int i = 0; i < 2 + 3 * 2; ++i) f.serve(job);   // list + two connectors' accounts
  const std::string dump = registryJson(reg, true);
  TEST_ASSERT_NULL(strstr(dump.c_str(), "tagB"));
  ConnectorRegistry other;
  TEST_ASSERT_FALSE(loadRegistry(dump, "tagB", other));   // another key: nothing of it
  TEST_ASSERT_TRUE(other.connectors.empty());
  TEST_ASSERT_EQUAL_STRING("tagB", other.keyTag.c_str());
  ConnectorRegistry back;
  TEST_ASSERT_TRUE(loadRegistry(dump, "tagA", back));
  TEST_ASSERT_EQUAL(6, (int)back.connectors.size());
  TEST_ASSERT_EQUAL(2, (int)back.checkedCount());
  TEST_ASSERT_EQUAL_STRING("person@example.test", back.find("mail")->accounts[0].title.c_str());
  DiscoveryJob again(back);
  again.resume();
  std::string p;
  TEST_ASSERT_TRUE(again.next(p));
  TEST_ASSERT_EQUAL_STRING("/v1/connectors/beta/user/credentials", p.c_str());
  FakeMistral g = sixConnectors();
  TEST_ASSERT_EQUAL(4 * 3, g.runToEnd(again));
  TEST_ASSERT_EQUAL(6, (int)back.checkedCount());
  TEST_ASSERT_FALSE(loadRegistry("garbage\n", "tagA", other));
}

static void test_the_registry_is_bounded_in_entries_and_bytes() {
  FakeMistral f;
  std::vector<std::string> items;
  for (int i = 0; i < 60; ++i) items.push_back(item("c" + std::to_string(i) + std::string(80, 'n'), std::string(90, 'T')));
  f.answers["/v1/connectors?page_size=4"] = {200, page(items, "")};
  ConnectorRegistry reg;
  DiscoveryJob job(reg);
  job.start();
  f.serve(job);
  TEST_ASSERT_EQUAL((int)kRegMaxConnectors, (int)reg.connectors.size());
  TEST_ASSERT_TRUE(reg.connectors[0].name.size() <= kRegMaxField);
  // Every connector full of accounts with the longest fields still fits the file bound.
  for (auto& c : reg.connectors)
    for (size_t a = 0; a < kRegMaxAccountsPerConnector && reg.accountCount() < kRegMaxAccounts; ++a) {
      DiscoveredAccount acc;
      acc.cred = std::string(200, 'c');
      acc.title = std::string(200, 't');
      acc.handle = std::string(200, 'h');
      acc.note = std::string(400, 'n');
      acc.cred = regClip(acc.cred, kRegMaxField);
      acc.title = regClip(acc.title, kRegMaxField);
      acc.handle = regClip(acc.handle, kRegMaxField);
      acc.note = regClip(acc.note, kRegMaxNote);
      c.accounts.push_back(acc);
    }
  const std::string dump = registryJson(reg, true);
  TEST_ASSERT_TRUE(dump.size() <= kRegistryMaxBytes);
  ConnectorRegistry back;
  TEST_ASSERT_TRUE(loadRegistry(dump, "", back));
  TEST_ASSERT_EQUAL((int)kRegMaxAccounts, (int)back.accountCount());
  // A tab or a line break in an owner's title never breaks a record.
  TEST_ASSERT_EQUAL_STRING("a b c", regClip("a\tb\nc", 64).c_str());
  // Clipped on a UTF-8 boundary.
  TEST_ASSERT_EQUAL_STRING("ab", regClip("ab\xc3\xa9", 3).c_str());
}

static void test_the_route_json_says_not_checked_and_counts() {
  FakeMistral f = sixConnectors();
  ConnectorRegistry reg;
  reg.keyTag = "secret-tag";
  DiscoveryJob job(reg);
  job.start();
  f.runToEnd(job);
  const std::string j = registryJson(reg, false);
  TEST_ASSERT_NOT_NULL(strstr(j.c_str(), "\"state\":\"not checked\""));
  TEST_ASSERT_NOT_NULL(strstr(j.c_str(), "\"scope\":\"workspace\""));
  TEST_ASSERT_NOT_NULL(strstr(j.c_str(), "\"checked\":6"));
  TEST_ASSERT_NOT_NULL(strstr(j.c_str(), "\"total\":6"));
  TEST_ASSERT_NOT_NULL(strstr(j.c_str(), "\"accounts\":4"));
  TEST_ASSERT_NOT_NULL(strstr(j.c_str(), "\"connected\":2"));
  TEST_ASSERT_NULL(strstr(j.c_str(), "secret-tag"));
}

static void test_the_card_answer_follows_the_registry() {
  FakeMistral f = sixConnectors();
  ConnectorRegistry reg;
  DiscoveryJob job(reg);
  job.start();
  f.runToEnd(job);
  MistralWorkspace ws;
  workspaceFromRegistry(reg, ws);
  TEST_ASSERT_TRUE(ws.probed);
  TEST_ASSERT_TRUE(ws.isListed("alpha"));
  TEST_ASSERT_TRUE(ws.isListed(reg.find("alpha")->id));
  TEST_ASSERT_FALSE(ws.isSignedIn("cal"));   // Mistral's is_authenticated (false here), not the accounts
  TEST_ASSERT_FALSE(ws.isSignedIn("alpha"));
  TEST_ASSERT_FALSE(ws.isListed("absent"));
}


// ---- closing round (review of 799dab061) -------------------------------------------------------
// Deep nesting from the provider never grows the scanner's stack past kMaxDepth: the containers
// are walked, not stored, and the scan still ends cleanly.
static void test_deep_nesting_is_walked_not_stored() {
  struct Count : JsonScan::Sink {
    int maxDepth = 0, values = 0;
    void onValue(const JsonScan& s, const std::string&, const std::string&, bool, bool) override {
      ++values;
      if (s.depth() > maxDepth) maxDepth = s.depth();
    }
    void onClose(const JsonScan& s) override {
      if (s.depth() > maxDepth) maxDepth = s.depth();
    }
  } sink;
  JsonScan scan(sink);
  const std::string open(100000, '['), close(100000, ']');
  scan.feed("{\"a\":", 5);
  scan.feed(open.data(), open.size());
  scan.feed("1", 1);
  scan.feed(close.data(), close.size());
  scan.feed(",\"b\":2}", 7);
  TEST_ASSERT_TRUE(scan.depth() <= JsonScan::kMaxDepth);
  TEST_ASSERT_TRUE(sink.maxDepth <= JsonScan::kMaxDepth);
  TEST_ASSERT_FALSE(scan.failed());
  TEST_ASSERT_TRUE(scan.done());
  TEST_ASSERT_EQUAL(1, sink.values);   // only "b": the value too deep is skipped, not misplaced
}

// A cursor that cycles never pages forever, and a name listed twice is kept once.
static void test_list_paging_is_bounded_and_deduplicated() {
  FakeMistral f;
  f.answers["/v1/connectors?page_size=4"] = {200, page({item("alpha", "Alpha")}, "QQ")};
  f.answers["/v1/connectors?page_size=4&cursor=QQ"] = {200, page({item("alpha", "Alpha"), item("beta", "Beta")}, "UlI")};
  f.answers["/v1/connectors?page_size=4&cursor=UlI"] = {200, page({}, "QQ")};
  for (const char* n : {"alpha", "beta"})
    for (const char* sc : {"user", "workspace", "organization"})
      f.answers[std::string("/v1/connectors/") + n + "/" + sc + "/credentials"] = {200, kEmptyCreds};
  ConnectorRegistry reg;
  DiscoveryJob job(reg);
  job.start();
  const int n = f.runToEnd(job);
  TEST_ASSERT_TRUE(n < 40);
  TEST_ASSERT_FALSE(job.running());
  TEST_ASSERT_EQUAL_STRING("no answer", reg.stopped.c_str());
  // The second shape: a repeat inside a finite list is dropped.
  FakeMistral g;
  g.answers["/v1/connectors?page_size=4"] = {200, page({item("alpha", "Alpha"), item("alpha", "Alpha")}, "")};
  for (const char* sc : {"user", "workspace", "organization"})
    g.answers[std::string("/v1/connectors/alpha/") + sc + "/credentials"] = {200, kEmptyCreds};
  ConnectorRegistry r2;
  DiscoveryJob j2(r2);
  j2.start();
  g.runToEnd(j2);
  TEST_ASSERT_EQUAL(1, (int)r2.connectors.size());
}

// Items past the bounds are not dropped silently, and the account cap counts this sweep only.
static void test_cut_lists_are_marked_and_the_cap_counts_this_sweep() {
  FakeMistral f;
  std::vector<std::string> items;
  for (int i = 0; i < 50; ++i) items.push_back(item("c" + std::to_string(i), "T"));
  f.answers["/v1/connectors?page_size=4"] = {200, page(items, "")};
  ConnectorRegistry reg;
  DiscoveryJob job(reg);
  job.start();
  f.runToEnd(job);
  TEST_ASSERT_TRUE(reg.cut);
  TEST_ASSERT_NOT_NULL(strstr(registryJson(reg, false).c_str(), "\"cut\":true"));
  // The cap: 32 accounts last time, 8 of them on the last connector; they move to the first.
  FakeMistral g;
  std::vector<std::string> five;
  for (int i = 0; i < 5; ++i) five.push_back(item("k" + std::to_string(i), "K"));
  g.answers["/v1/connectors?page_size=4"] = {200, page(five, "")};
  auto eight = [](const std::string& p) {
    std::vector<std::string> rows;
    for (int i = 0; i < 8; ++i) rows.push_back(cred(p + std::to_string(i), "t", i == 0));
    return creds(rows);
  };
  for (int i = 0; i < 5; ++i)
    for (const char* sc : {"user", "workspace", "organization"})
      g.answers["/v1/connectors/k" + std::to_string(i) + "/" + sc + "/credentials"] = {200, kEmptyCreds};
  for (int i = 1; i < 5; ++i) g.answers["/v1/connectors/k" + std::to_string(i) + "/user/credentials"] = {200, eight("a" + std::to_string(i))};
  ConnectorRegistry r2;
  DiscoveryJob j2(r2);
  j2.start();
  g.runToEnd(j2);
  TEST_ASSERT_EQUAL(32, (int)r2.accountCount());
  g.answers["/v1/connectors/k0/user/credentials"] = {200, eight("m")};
  g.answers["/v1/connectors/k4/user/credentials"] = {200, kEmptyCreds};
  j2.start();
  g.runToEnd(j2);
  TEST_ASSERT_EQUAL(8, (int)r2.find("k0")->accounts.size());
  TEST_ASSERT_EQUAL(32, (int)r2.accountCount());
  TEST_ASSERT_FALSE(r2.cut);
}

// The cards' signed-in hint keeps Mistral's own is_authenticated meaning (no model line changes).
static void test_signed_in_follows_is_authenticated_not_accounts() {
  FakeMistral f = sixConnectors();
  std::string p1 = page({item("alpha", "Alpha"), item("mail", "Mail"), item("beta", "Beta"), item("cal", "Calendar")},
                        "Y3Vyc29yLTE=");
  const std::string from = "\"name\":\"beta\"";
  const size_t at = p1.find("\"is_authenticated\":false", p1.find(from));
  p1.replace(at, strlen("\"is_authenticated\":false"), "\"is_authenticated\":true");
  f.answers["/v1/connectors?page_size=4"] = {200, p1};
  ConnectorRegistry reg;
  reg.keyTag = "t";
  DiscoveryJob job(reg);
  job.start();
  f.runToEnd(job);
  MistralWorkspace ws;
  workspaceFromRegistry(reg, ws);
  TEST_ASSERT_TRUE(ws.isSignedIn("beta"));   // Mistral says so, no account
  TEST_ASSERT_FALSE(ws.isSignedIn("cal"));   // accounts, but Mistral says not signed in
  TEST_ASSERT_TRUE(ws.isListed("cal"));
  ConnectorRegistry back;
  TEST_ASSERT_TRUE(loadRegistry(registryJson(reg, true), "t", back));
  MistralWorkspace ws2;
  workspaceFromRegistry(back, ws2);
  TEST_ASSERT_TRUE(ws2.isSignedIn("beta"));
}

// Lane E2-C6 item 5: a list item's own title is the heading; locale.name.en only when it has none (either order);
// neither: the raw name (the page's fallback, an empty title here).
static void test_the_title_is_the_items_own_then_its_locale_name() {
  FakeMistral f = sixConnectors();
  std::string p1 = page({item("alpha", "Alpha"), item("mail", ""), item("beta", "Beta"), item("cal", "Calendar")},
                        "Y3Vyc29yLTE=");
  // A title before the locale (in place of the null), or after it (the null left where it was).
  auto retitle = [&p1](const std::string& name, const std::string& title, bool after) {
    const size_t at = p1.find("\"name\":\"" + name + "\"");
    if (after) {
      p1.insert(p1.find(",\"is_custom\"", at), ",\"title\":\"" + title + "\"");
      return;
    }
    const size_t t = p1.find("\"title\":null", at);
    p1.replace(t, strlen("\"title\":null"), "\"title\":\"" + title + "\"");
  };
  retitle("mail", "Gmail", false);
  retitle("cal", "Google Calendar", true);
  f.answers["/v1/connectors?page_size=4"] = {200, p1};
  f.answers["/v1/connectors/mail/user/credentials"] = {200, kEmptyCreds};
  ConnectorRegistry reg;
  reg.keyTag = "t";
  DiscoveryJob job(reg);
  job.start();
  f.runToEnd(job);
  TEST_ASSERT_EQUAL_STRING("Gmail", reg.find("mail")->title.c_str());
  TEST_ASSERT_EQUAL_STRING("Google Calendar", reg.find("cal")->title.c_str());
  TEST_ASSERT_EQUAL_STRING("Alpha", reg.find("alpha")->title.c_str());
  TEST_ASSERT_TRUE(registryJson(reg, false).find("\"title\":\"Gmail\"") != std::string::npos);
}

// Lane E2-Z79 item 3: the "key accepted" flag's life. Set by the first HTTP 200 the key gets; never by a refusal;
// kept with the registry (a restart reads it back); gone with a registry of another key; and a whoami 200 sets it too.
static void test_the_key_accepted_flag_lives_with_its_key() {
  {
    FakeMistral f;
    f.answers["/v1/connectors?page_size=4"] = {401, "{\"detail\":\"Unauthorized\"}"};
    ConnectorRegistry reg;
    reg.keyTag = "t";
    DiscoveryJob job(reg);
    job.start();
    f.runToEnd(job);
    TEST_ASSERT_FALSE(reg.accepted);   // a refusal never sets it
    TEST_ASSERT_TRUE(registryJson(reg, false).find("accepted") == std::string::npos);
  }
  FakeMistral f = sixConnectors();
  ConnectorRegistry reg;
  reg.keyTag = "t";
  DiscoveryJob job(reg);
  job.start();
  TEST_ASSERT_FALSE(reg.accepted);
  f.serve(job);   // the first list page: 200
  TEST_ASSERT_TRUE(reg.accepted);
  ConnectorRegistry back;
  TEST_ASSERT_TRUE(loadRegistry(registryJson(reg, true), "t", back));
  TEST_ASSERT_TRUE(back.accepted);   // a restart reads it back
  ConnectorRegistry other;
  TEST_ASSERT_FALSE(loadRegistry(registryJson(reg, true), "t2", other));
  TEST_ASSERT_FALSE(other.accepted);   // another key's registry is never read
  TEST_ASSERT_TRUE(registryJson(reg, false).find("\"accepted\":true") != std::string::npos);
  // Closing round B: a later sweep the key is refused in (401) clears it, and a reload keeps it cleared.
  f.runToEnd(job);
  ConnectorRegistry again;
  TEST_ASSERT_TRUE(loadRegistry(registryJson(reg, true), "t", again));
  FakeMistral refused;
  refused.answers["/v1/connectors?page_size=4"] = {401, "{\"detail\":\"Unauthorized\"}"};
  DiscoveryJob job2(again);
  job2.start();
  refused.runToEnd(job2);
  TEST_ASSERT_FALSE(again.accepted);
  ConnectorRegistry reloaded;
  TEST_ASSERT_TRUE(loadRegistry(registryJson(again, true), "t", reloaded));
  TEST_ASSERT_FALSE(reloaded.accepted);
}

// Ruling 178: a tools ask answered 401 mid-sweep is that connector's sign-in: the ask is given up at once (no
// retries), the sweep goes on and ends, nothing reads "key refused", the accepted flag stays, the tools stay unknown.
static void test_a_tools_ask_refused_mid_sweep_is_that_connectors_alone() {
  FakeMistral f = sixConnectors();
  f.answers["/v1/connectors/mail/tools"] = {401, "{\"detail\":\"Unauthorized\"}"};
  ConnectorRegistry reg;
  reg.keyTag = "t";
  DiscoveryJob job(reg);
  job.start();
  for (int i = 0; i < 10 && reg.phase == SweepPhase::List; ++i) f.serve(job);   // the list's pages: 200
  TEST_ASSERT_TRUE(reg.phase == SweepPhase::Credentials);   // mid-sweep: the accounts are being read
  TEST_ASSERT_TRUE(reg.accepted);
  job.askTools("mail");
  f.runToEnd(job);
  int toolsAsked = 0;
  for (const auto& a : f.asked) toolsAsked += a == "/v1/connectors/mail/tools";
  TEST_ASSERT_EQUAL(1, toolsAsked);   // a refusal is final: asked once
  TEST_ASSERT_FALSE(job.running());
  TEST_ASSERT_EQUAL_STRING("", reg.stopped.c_str());
  TEST_ASSERT_TRUE(reg.refreshed > 0);   // the sweep ended
  TEST_ASSERT_TRUE(reg.accepted);
  TEST_ASSERT_EQUAL(-1, reg.find("mail")->tools);
}

// ---- round 3 (closing check of 82a17607d) --------------------------------------------------------
// Mistral lists a connector as inactive: it is not usable, as the single probe's parser ruled.
static void test_an_inactive_connector_is_not_listed_for_the_cards() {
  FakeMistral f = sixConnectors();
  std::string p1 = page({item("alpha", "Alpha"), item("mail", "Mail"), item("beta", "Beta"), item("cal", "Calendar")},
                        "Y3Vyc29yLTE=");
  const size_t at = p1.find("\"is_custom\":true", p1.find("\"name\":\"beta\""));
  p1.insert(at, "\"active\":false,");
  f.answers["/v1/connectors?page_size=4"] = {200, p1};
  ConnectorRegistry reg;
  reg.keyTag = "t";
  DiscoveryJob job(reg);
  job.start();
  f.runToEnd(job);
  MistralWorkspace ws;
  workspaceFromRegistry(reg, ws);
  TEST_ASSERT_FALSE(ws.isListed("beta"));
  TEST_ASSERT_TRUE(ws.isListed("alpha"));
  ConnectorRegistry back;   // kept across a restart
  TEST_ASSERT_TRUE(loadRegistry(registryJson(reg, true), "t", back));
  MistralWorkspace ws2;
  workspaceFromRegistry(back, ws2);
  TEST_ASSERT_FALSE(ws2.isListed("beta"));
}

// "" is a legal member key (a custom connector's schema may carry one): the sweep goes on.
static void test_an_empty_member_key_is_legal_json() {
  FakeMistral f = sixConnectors();
  std::string p2 = page({item("gamma", "Gamma", 1), item("delta", "Delta")}, "");
  const size_t at = p2.find("\"properties\":{\"q\":");
  TEST_ASSERT_TRUE(at != std::string::npos);
  p2.insert(at + strlen("\"properties\":{"), "\"\":{\"type\":\"string\"},");
  f.answers["/v1/connectors?page_size=4&cursor=Y3Vyc29yLTE%3D"] = {200, p2};
  ConnectorRegistry reg;
  DiscoveryJob job(reg);
  job.start();
  f.runToEnd(job);
  TEST_ASSERT_EQUAL_STRING("", reg.stopped.c_str());
  TEST_ASSERT_EQUAL(6, (int)reg.connectors.size());
}

// A page that answers its own cursor again stops with a reason and keeps the last list.
static void test_a_stuck_cursor_stops_and_keeps_the_last_list() {
  FakeMistral f = sixConnectors();
  ConnectorRegistry reg;
  DiscoveryJob job(reg);
  job.start();
  f.runToEnd(job);
  TEST_ASSERT_EQUAL(6, (int)reg.connectors.size());
  f.answers["/v1/connectors?page_size=4&cursor=Y3Vyc29yLTE%3D"] = {200, page({item("gamma", "Gamma")}, "Y3Vyc29yLTE=")};
  job.start();
  f.runToEnd(job);
  TEST_ASSERT_EQUAL_STRING("no answer", reg.stopped.c_str());
  TEST_ASSERT_EQUAL(6, (int)reg.connectors.size());
  TEST_ASSERT_EQUAL(3, (int)reg.find("cal")->accounts.size());
}

// The cut flag found in the list survives a restart in the credentials phase.
static void test_the_cut_flag_survives_a_restart() {
  FakeMistral f;
  std::vector<std::string> items;
  for (int i = 0; i < 50; ++i) items.push_back(item("c" + std::to_string(i), "T"));
  f.answers["/v1/connectors?page_size=4"] = {200, page(items, "")};
  ConnectorRegistry reg;
  reg.keyTag = "t";
  DiscoveryJob job(reg);
  job.start();
  f.serve(job);   // the list lands; credentials next
  ConnectorRegistry back;
  TEST_ASSERT_TRUE(loadRegistry(registryJson(reg, true), "t", back));
  DiscoveryJob again(back);
  again.resume();
  f.runToEnd(again);
  TEST_ASSERT_TRUE(back.phase == SweepPhase::Idle);
  TEST_ASSERT_TRUE(back.cut);
}

// Lane E2-FBK1: the consent switch waits for the discovery pass. The page is served what the person put, nothing else changed.
static void test_fbk1_the_served_switch_is_the_wish_until_it_is_stored() {
  nimbus::orch::ConnectorRegistry r;
  r.keyTag = "tag1";
  nimbus::orch::DiscoveredConnector c;
  c.name = c.id = "mailx";
  c.title = "\"share\":false, \"share\":true";   // a title that looks like the key
  r.connectors.push_back(c);
  const std::string off = registryJson(r, false);
  r.shareOtherHeads = true;
  const std::string on = registryJson(r, false);
  TEST_ASSERT_TRUE(on != off);
  for (const std::string* stored : {&off, &on}) {
    TEST_ASSERT_EQUAL_STRING(stored->c_str(), nimbus::orch::shareAsWished(*stored, 0).c_str());
    TEST_ASSERT_EQUAL_STRING(on.c_str(), nimbus::orch::shareAsWished(*stored, 1).c_str());
    TEST_ASSERT_EQUAL_STRING(off.c_str(), nimbus::orch::shareAsWished(*stored, 2).c_str());
  }
  TEST_ASSERT_EQUAL_STRING("null", nimbus::orch::shareAsWished("null", 1).c_str());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_scan_reports_the_same_values_whatever_the_chunking);
  RUN_TEST(test_scan_marks_broken_input_failed);
  RUN_TEST(test_http_answer_splits_status_and_body_across_chunks);
  RUN_TEST(test_a_full_sweep_pages_the_list_by_cursor_then_reads_three_scopes_each);
  RUN_TEST(test_a_turn_mid_answer_resumes_the_same_request_without_spending_a_try);
  RUN_TEST(test_failures_retry_then_stop_with_a_reason_and_a_refused_key_stops_at_once);
  RUN_TEST(test_a_second_sweep_keeps_the_last_answer_visible_and_drops_a_removed_account);
  RUN_TEST(test_tools_are_read_only_when_asked_and_count_the_read_only_marking);
  RUN_TEST(test_the_registry_is_bound_to_its_key_and_resumes_after_a_restart);
  RUN_TEST(test_the_registry_is_bounded_in_entries_and_bytes);
  RUN_TEST(test_the_route_json_says_not_checked_and_counts);
  RUN_TEST(test_the_card_answer_follows_the_registry);
  RUN_TEST(test_deep_nesting_is_walked_not_stored);
  RUN_TEST(test_list_paging_is_bounded_and_deduplicated);
  RUN_TEST(test_cut_lists_are_marked_and_the_cap_counts_this_sweep);
  RUN_TEST(test_signed_in_follows_is_authenticated_not_accounts);
  RUN_TEST(test_an_inactive_connector_is_not_listed_for_the_cards);
  RUN_TEST(test_an_empty_member_key_is_legal_json);
  RUN_TEST(test_a_stuck_cursor_stops_and_keeps_the_last_list);
  RUN_TEST(test_the_cut_flag_survives_a_restart);
  RUN_TEST(test_the_title_is_the_items_own_then_its_locale_name);
  RUN_TEST(test_the_key_accepted_flag_lives_with_its_key);
  RUN_TEST(test_a_tools_ask_refused_mid_sweep_is_that_connectors_alone);
  RUN_TEST(test_fbk1_the_served_switch_is_the_wish_until_it_is_stored);
  return UNITY_END();
}

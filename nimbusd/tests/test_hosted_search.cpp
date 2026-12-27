// test_hosted_search - lane E2-HST1 (design v6.5.0 B4 to B7): a web search on a whole Virtual Nimbus, from the head's call
// of web_search to the request on the wire and back, for each key that brings one:
//   (a) an own OpenAI key, an own Anthropic key and Cumulo's: nothing is sent before the owner read the price; then the
//       provider's own search with that key, its answer and its sources to the head, and its cost to the limits;
//   (b) Cumulo's first way is gone: the next one searches; the last one gone: closed until Cumulo's next list;
//   (c) past the limit and switched off: no request;
//   (d) a refused key: the owner's assistant reads why, another person's does not, and nothing is counted.
// The answers have the shape the providers document in public, with made-up words and urls. No key is real.
#include <cstdio>
#include <string>
#include <vector>

#include "ability_instance.h"
#include "nimbus/orch/spend_ceiling.h"

namespace {

namespace o = nimbus::orch;
namespace sp = harness_test::scripted;
using ndtest::answer;
using ndtest::has;
using o::Ability;
using o::AbilityState;

const char kResponses[] = "/v1/responses", kMessages[] = "/v1/messages";
const char kList[] = R"({"v":1,"charged":true,"abilities":[{"id":"web_search","open":true,"via":[
 {"upstream":"openai","path":"/v1/responses","tool":"web_search","model":"gpt-6-luna","unit":"search","micro_usd":10000,"credits":2,"credits_max":5,"cap":2},
 {"upstream":"anthropic","path":"/v1/messages","tool":"web_search_20250305","model":"claude-haiku-5-5","unit":"search","micro_usd":10000,"credits":2,"credits_max":5,"cap":3}]}]})";
const char kFoundOpenAi[] = R"({"id":"resp_1","status":"completed","model":"gpt-6-luna",
"output":[{"type":"web_search_call","id":"ws_1","status":"completed","action":{"type":"search","query":"harbour bridge opening"}},
 {"type":"message","id":"msg_1","status":"completed","role":"assistant","content":[{"type":"output_text",
  "text":"The bridge opened on 3 May 2026.","annotations":[
   {"type":"url_citation","start_index":0,"end_index":31,"url":"https://news.example/a","title":"Bridge opens"}]}]}],
"usage":{"input_tokens":5400,"output_tokens":120,"total_tokens":5520}})";
const char kFoundAnthropic[] = R"({"id":"msg_1","type":"message","role":"assistant","model":"claude-haiku-5-5",
"content":[{"type":"server_tool_use","id":"srvtoolu_1","name":"web_search","input":{"query":"harbour bridge opening"}},
 {"type":"web_search_tool_result","tool_use_id":"srvtoolu_1","content":[
  {"type":"web_search_result","url":"https://news.example/a","title":"Bridge opens","encrypted_content":"RW5j","page_age":"May 4, 2026"}]},
 {"type":"text","text":"The bridge opened on 3 May 2026.","citations":[{"type":"web_search_result_location",
  "url":"https://news.example/a","title":"Bridge opens","encrypted_index":"RW5j","cited_text":"opened on 3 May"}]}],
"stop_reason":"end_turn","usage":{"input_tokens":6039,"output_tokens":131,"server_tool_use":{"web_search_requests":1}}})";
const char kGone[] = "{\"error\":{\"code\":\"model_not_found\"}}";

// What the instance's limits heard of a search, which they count as a sub-agent's: "whose micro tokens-in", in order.
std::vector<std::string>& spent() {
  static std::vector<std::string> v;
  return v;
}

struct Inst : ndtest::AbilityInst {
  Inst(const std::string& tag, const char* env) : AbilityInst(tag, env) {
    std::string err;
    (void)rig->telegramAccess().approve("777", "Sam", err);
    spent().clear();
    o::installSeamMeter(+[](o::SpendSeam seam, const char* provider, const o::TurnSpend& t, uint64_t micro) {
      if (seam != o::SpendSeam::Sub) return;
      uint32_t in = 0;
      for (size_t k = 0; k < t.n; ++k) in += t.slot[k].in;
      spent().push_back(std::string(provider) + " " + std::to_string(micro) + " " + std::to_string(in));
    });
  }
  ~Inst() { o::installSeamMeter(nullptr); }
  // One turn whose head searches and then answers. The search's result, as the head read it.
  std::string turn(const std::string& chat = "owner") {
    model.push(sp::call("web_search", "{\"query\":\"when did the harbour bridge open\"}"));
    model.push(sp::say("On 3 May."));
    (void)host->say(chat, "When did it open?", chat == "owner" ? "web" : "tg");
    const std::string body = model.last().body;
    return body.substr(body.rfind("tool_result"));
  }
  size_t searched() const { return sentTo(kResponses) + sentTo(kMessages); }
  AbilityState state() const { return rig->abilityState(Ability::Search); }
};

std::string headerOf(const agent::HttpRequest& q, const char* name) {
  for (const auto& h : q.headers)
    if (h.first == name) return h.second;
  return "";
}

void caseEachKey(ndtest::Ctx& c) {
  std::printf("  (a) each key that brings a search\n");
  // The fee: one search at its price; over Cumulo, with the tokens, at least the 2 credits (0.02 USD) the person pays.
  const struct { const char *env, *host, *path, *header, *value, *found, *who, *tokens, *fee; } of[] = {
      {"OPENAI_API_KEY", "api.openai.com", kResponses, "Authorization", "Bearer cumulo_sk_test_ability", kFoundOpenAi, "openai ", "5400", "10000"},
      {"ANTHROPIC_API_KEY", "api.anthropic.com", kMessages, "x-api-key", "cumulo_sk_test_ability", kFoundAnthropic, "anthropic ", "6039", "10000"},
      {"CUMULO_API_KEY", nimbusd::kCumuloHost, kResponses, "Authorization", "Bearer cumulo_sk_test_ability", kFoundOpenAi, "cumulo ", "5400", "19400"}};
  for (const auto& k : of) {
    const std::string who = k.who;
    Inst i("hse-a", k.env);
    if (who == "cumulo ") i.list(200, kList);
    std::string read = i.turn();
    c.ok(i.searched() == 0 && !has(read, "3 May"), who + "before its price was told: no request: " + read);
    i.told();
    i.http.script.push_back(answer(k.host, k.path, 200, k.found));
    read = i.turn();
    c.ok(i.searched() == 1 && i.lastTo(k.path).host == k.host && headerOf(i.lastTo(k.path), k.header) == k.value, who + "then one, with that key");
    c.ok(has(i.lastTo(k.path).body, "web_search") && has(i.lastTo(k.path).body, "when did the harbour bridge open"), who + "for the words that were asked");
    c.ok(has(read, "The bridge opened on 3 May 2026.") && has(read, "https://news.example/a"), who + "the head reads the answer and its source: " + read);
    std::string cost;
    for (const std::string& one : spent()) cost += "[" + one + "]";
    c.eq(cost, "[" + who + "0 " + k.tokens + "][" + who + k.fee + " 0]", who + "the limits hear of its tokens and of one search");
  }
}

void caseNextWay(ndtest::Ctx& c) {
  std::printf("  (b) one of Cumulo's ways is gone\n");
  Inst i("hse-b", "CUMULO_API_KEY");
  i.list(200, kList);
  i.told();
  i.http.script.push_back(answer(nimbusd::kCumuloHost, kResponses, 404, kGone));
  i.http.script.push_back(answer(nimbusd::kCumuloHost, kMessages, 200, kFoundAnthropic));
  std::string read = i.turn();
  c.ok(i.sentTo(kResponses) == 1 && i.sentTo(kMessages) == 1 && has(read, "3 May 2026"), "the next one searches: " + read);
  c.ok(i.state() == AbilityState::Ok, "and it stays open");
  i.http.script.push_back(answer(nimbusd::kCumuloHost, kResponses, 404, kGone));
  i.http.script.push_back(answer(nimbusd::kCumuloHost, kMessages, 404, kGone));
  (void)i.turn();
  c.ok(i.searched() == 4 && i.state() == AbilityState::Paused, "both gone: closed until the next list");
  (void)i.turn();
  c.eqi((long)i.searched(), 4, "and nothing is sent");
}

void caseClosed(ndtest::Ctx& c) {
  std::printf("  (c) past the limit, and switched off\n");
  Inst i("hse-c", "OPENAI_API_KEY");
  i.told();
  c.ok(i.rig->updateSettings([](nimbusd::HostedSettings& s) { s.abil = o::withOn(s.abil, Ability::Search, false); }), "off");
  (void)i.turn();
  c.ok(i.searched() == 0 && i.state() == AbilityState::Off, "switched off: no request");
  c.ok(i.rig->updateSettings([](nimbusd::HostedSettings& s) { s.abil = o::withOn(s.abil, Ability::Search, true); }), "on");
  c.ok(i.state() == AbilityState::Ok, "it could search");
  o::installSpendFreeze(+[] { return true; });
  c.ok(i.state() != AbilityState::Ok, "past the limit it cannot");
  (void)i.rig->webSearchDeps().search("figs", 3);
  c.eqi((long)i.searched(), 0, "and nothing is sent, however it is called");
}

void caseRefused(ndtest::Ctx& c) {
  std::printf("  (d) a refused key\n");
  for (const char* chat : {"777", "owner"}) {
    Inst i("hse-d", "ANTHROPIC_API_KEY");
    i.told();
    i.http.script.push_back(answer("api.anthropic.com", kMessages, 401, "{\"type\":\"error\",\"error\":{\"type\":\"authentication_error\"}}"));
    const std::string read = i.turn(chat);
    if (std::string(chat) == "owner") c.ok(has(read, "401"), "the owner's assistant reads why: " + read);
    else c.ok(!has(read, "401") && !has(read, "authentication"), "another person's does not: " + read);
    c.ok(i.searched() == 1 && spent().empty(), "one request, and nothing is counted");
  }
}

}  // namespace

int main() {
  ndtest::Ctx c;
  c.suite = "a web search on a hosted instance";
  std::printf("=== %s ===\n", c.suite);
  setenv("NIMBUSD_TEST_CLOCK", "1", 1);
  caseEachKey(c);
  caseNextWay(c);
  caseClosed(c);
  caseRefused(c);
  std::printf("%d checks, %d failures\n", c.checks, c.failures);
  return c.failures ? 1 : 0;
}

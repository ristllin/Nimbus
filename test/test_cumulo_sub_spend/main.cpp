// Lane E2-CUM1 (sweep "only a Cumulo key", hosted-out-1 = tests-page-1): what a helper over Cumulo costs is booked at the
// price of the upstream that ran it. The device's own adapter (src/agent/adapters/cumulo_adapter.cpp) is compiled whole and
// driven over a scripted transport; the meter's sink is the one place every limit hears from. Red before: the bare model
// name went to the meter, a bare name reads as OpenAI's, and a Claude, Mistral or Z.ai helper cost OpenAI's dearest price.
#include <unity.h>

#include <cstring>
#include <string>
#include <vector>

#include "../../src/agent/adapters/cumulo_adapter.cpp"
#include "../support/fake_provider_deps.h"
#include "nimbus/orch/model_price_defaults.h"
#include "nimbus/orch/provider_park.h"
#include "nimbus/orch/seam_meter.h"
#include "nimbus/orch/usage_ledger.h"

using namespace nimbus::orch;
using harness_test::Exchange;
using harness_test::FakeProviderDeps;

namespace {

FakeProviderDeps* g_net = nullptr;
std::string g_stored;   // the owner's helper model on Cumulo

struct Heard {
  SpendSeam seam;
  std::string provider, model;
  uint64_t micro;
};
std::vector<Heard> g_heard;
void sink(SpendSeam seam, const char* provider, const TurnSpend& s, uint64_t more) {
  g_heard.push_back({seam, provider, s.n ? s.slot[0].model : "", addSatMicro(UsageLedger().priceTurnMicro(s), more)});
}

constexpr const char* kUpstreams[] = {"openai", "anthropic", "mistral", "zai"};
constexpr uint32_t kIn = 20000, kOut = 2000;

Exchange answered(bool anthropic) {
  Exchange e;
  const std::string in = std::to_string(kIn), out = std::to_string(kOut);
  e.body = anthropic ? "{\"stop_reason\":\"end_turn\",\"content\":[{\"type\":\"text\",\"text\":\"done\"}],\"usage\":{\"input_tokens\":" + in +
                           ",\"output_tokens\":" + out + "}}"
                     : "{\"choices\":[{\"finish_reason\":\"stop\",\"message\":{\"content\":\"done\"}}],\"usage\":{\"prompt_tokens\":" + in +
                           ",\"completion_tokens\":" + out + "}}";
  return e;
}

uint64_t rowCost(const BuiltinPrice& p) { return ((uint64_t)kIn * p.microIn + (uint64_t)kOut * p.microOut) / 1000000; }

// A model a helper can run: a priced text model by its own name (not a slot's default, not the tier of a long prompt).
bool runs(const BuiltinPrice& p) { return p.microOut && std::strcmp(p.family, "*") != 0 && !std::strchr(p.family, ':'); }

agent::Directive task(const char* model) {
  agent::Directive d;
  d.category = "ops";
  d.instruction = "look it up";
  d.model = model;
  return d;
}

}  // namespace

// ---- the device's other modules, as the adapter calls them ---------------------------------------------------------
namespace agent {
namespace store {
String cumuloKey() { return String("cumulo_sk_test"); }
bool hasCumuloKey() { return true; }
String cumuloBase() { return String(); }
String subModel(const String&) { return String(g_stored.c_str()); }
String orchModel(const String&) { return String(); }
}  // namespace store
providers::ProviderDeps deviceProviderDeps() { return g_net->contract(); }
}  // namespace agent

void setUp() {
  g_heard.clear();
  g_stored.clear();
  providerPark().clear();
  installSeamMeter(&sink);
}
void tearDown() { installSeamMeter(nullptr); }

// Every priced model of every upstream, chosen as the helper model on the page and named for one run.
static void test_a_helper_costs_what_its_upstream_charges() {
  for (const char* up : kUpstreams) {
    size_t models = 0;
    for (const BuiltinPrice& row : kBuiltinPrices) {
      if (std::strcmp(row.slot, up) != 0 || !runs(row)) continue;
      ++models;
      for (const bool named : {false, true}) {
        g_heard.clear();
        FakeProviderDeps net;
        g_net = &net;
        net.http.script.push_back(answered(!std::strcmp(up, "anthropic")));
        const std::string sel = std::string(up) + "/" + row.family;
        g_stored = named ? "openai/gpt-5.6-luna" : sel;
        char job[72] = {};
        agent::CumuloAdapter adapter;
        TEST_ASSERT_TRUE_MESSAGE(adapter.dispatch(task(named ? sel.c_str() : ""), job) == agent::FabricErr::Ok, sel.c_str());
        TEST_ASSERT_EQUAL_STRING((std::string("/router/") + up).c_str(),
                                 net.http.seen.back().path.substr(0, std::strlen(up) + 8).c_str());
        TEST_ASSERT_EQUAL_size_t_MESSAGE(1, g_heard.size(), sel.c_str());
        TEST_ASSERT_TRUE(g_heard[0].seam == SpendSeam::Sub);
        TEST_ASSERT_EQUAL_STRING("cumulo", g_heard[0].provider.c_str());
        TEST_ASSERT_EQUAL_MESSAGE(0, g_heard[0].model.find(std::string(up) + "/"), (sel + " as " + g_heard[0].model).c_str());
        TEST_ASSERT_EQUAL_UINT64_MESSAGE(rowCost(row), g_heard[0].micro, sel.c_str());
      }
    }
    TEST_ASSERT_TRUE_MESSAGE(models > 0, up);
  }
}

// A helper that named no usage counts an estimate, and one that got no answer the wire's: at the same upstream's price.
static void test_an_estimate_is_filed_at_the_upstream_too() {
  for (const char* up : kUpstreams)
    for (const bool lost : {false, true}) {
      g_heard.clear();
      FakeProviderDeps net;
      g_net = &net;
      Exchange e = answered(!std::strcmp(up, "anthropic"));
      e.body = e.body.substr(0, e.body.find(",\"usage\"")) + "}";
      if (lost) e = harness_test::transportCut(1000);
      net.http.script.push_back(e);
      const char* model = !std::strcmp(up, "openai") ? "gpt-5.6-luna" : !std::strcmp(up, "anthropic") ? "claude-haiku-5-5"
                          : !std::strcmp(up, "mistral") ? "mistral-small" : "glm-5.3-flash";
      g_stored = std::string(up) + "/" + model;
      char job[72] = {};
      agent::CumuloAdapter adapter;
      (void)adapter.dispatch(task(""), job);
      TEST_ASSERT_EQUAL_size_t_MESSAGE(1, g_heard.size(), g_stored.c_str());
      TEST_ASSERT_TRUE(g_heard[0].seam == (lost ? SpendSeam::Wire : SpendSeam::Sub));
      TEST_ASSERT_EQUAL_STRING("cumulo", g_heard[0].provider.c_str());
      TEST_ASSERT_EQUAL_STRING(g_stored.c_str(), g_heard[0].model.c_str());
    }
}

// The other endpoints of the same wire keep their own name and price: Z.ai on its own key, and a server of the person's own.
static void test_other_endpoints_of_the_wire_are_filed_as_before() {
  struct Case { const char *host, *base, *tag, *model; };
  for (const Case& k : {Case{"api.z.ai", "/api/paas/v4", "zai", "glm-5.3"}, Case{"llm.example.net", "/v1", "custom", "my-model"},
                        Case{"llm.example.net", "/v1", "custom", "org/my-model"}}) {
    g_heard.clear();
    FakeProviderDeps net;
    net.http.script.push_back(answered(false));
    const agent::providers::ProviderDeps pd = net.contract();
    agent::providers::CompatEndpoint ep;
    ep.host = k.host, ep.basePath = k.base, ep.key = "k", ep.model = k.model, ep.backendTag = k.tag;
    char job[72] = {};
    TEST_ASSERT_TRUE(agent::providers::openaiCompatDispatch(pd, ep, task(""), job) == agent::FabricErr::Ok);
    TEST_ASSERT_EQUAL_size_t(1, g_heard.size());
    TEST_ASSERT_EQUAL_STRING(k.tag, g_heard[0].provider.c_str());
    TEST_ASSERT_EQUAL_STRING(k.model, g_heard[0].model.c_str());
  }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_a_helper_costs_what_its_upstream_charges);
  RUN_TEST(test_an_estimate_is_filed_at_the_upstream_too);
  RUN_TEST(test_other_endpoints_of_the_wire_are_filed_as_before);
  return UNITY_END();
}

#pragma once
#include <functional>
#include <string>
#include <vector>

#include "http.h"
#include "nimbus/orch/tool_registry.h"

// websearch - the portable half of the device's "web.search" capability (Tavily
// POST /search). Everything except the key lookup lives here, behind the
// HttpTransport seam, so the whole path is host-testable and runs unchanged in
// tools/harness-lab.
//
// ⚠ Why this exists as a portable unit at all: the device-only predecessor read
// the response into an Arduino String capped at 6000 bytes. Real Tavily replies
// for the default call shape (max_results=5, include_answer) measure 7-8 KB, so
// the JSON was truncated mid-string on EVERY search, failed to parse, and came
// back as an empty string that the caller reported as "network / no results".
// It had never once succeeded in the field. Going through HttpTransport::execJson
// stream-parses off the socket through a filter - only the handful of retained
// fields are stored - so response size stops being a failure mode.
namespace agent {
namespace websearch {

struct Result {
  bool        ok = false;
  std::string digest;  // model-facing text: answer + top hits
  std::string err;     // NAMES the cause when !ok - never a catch-all
  // Lane QW4 (CUM-776): the provider may have billed the call: it answered 2xx (whole or
  // not), or the request went out and no answer came back. Counted like a search.
  bool        billed = false;
  // The provider's own search ran instead of Tavily: not a Tavily call on its budget.
  bool        hosted = false;
  // Lane E2-SML2: `err` is the network's, or an empty answer's: nothing of the account and no words of the service in it.
  // Set only where that is known; any other error is marked (registerWebSearchTool).
  bool        noAnswer = false;
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
  // Lane E2-ABL1: how many searches the provider ran for this one call (its own count, for the meter; 0: not told).
  uint16_t    searches = 0;
  // A refusal's HTTP status and machine code (the router's reason, else the provider's): what nextAttempt() reads.
  int         status = 0;
  std::string code;
  // Cumulo's last row was refused as not there: the caller sets the ability's `gone` bit until the next list.
  bool        routeGone = false;
#endif
};

// One search round-trip. `maxResults` is clamped to [1,10].
//
// On failure `err` distinguishes the cases the caller has to tell apart: an
// empty key, a transport failure (with the transport's own reason), an HTTP
// status (with the provider's message when it sent one), and a response that
// arrived but would not parse. A search that legitimately matched nothing is a
// SUCCESS whose digest says so - callers must not infer "no results" from a
// failure, which is exactly the conflation the old adapter shipped.
// `alloc` binds the response document to the caller's allocator - on the device
// that is the PSRAM one, so the retained fields never sit in the ~46 KB internal
// heap (the same rule the provider adapters follow). Null uses the default.
Result search(HttpTransport& http, const std::string& apiKey,
              const std::string& query, int maxResults = 5,
              uint32_t timeoutMs = 20000,
              ArduinoJson::Allocator* alloc = nullptr);

// Response filter (exposed for tests): keeps answer/results[title,url,content]
// plus the provider's error message, and discards the bulky rest (images,
// follow-up questions, raw content, request ids).
void buildFilter(JsonDocument& filter);

// Render a parsed (filtered) response into the model-facing digest. Split out so
// the rendering is testable without a transport.
std::string renderDigest(const JsonDocument& doc, int maxResults);

#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
// Lane E2-ABL1: the digest of a search OpenAI or Anthropic ran: the answer, and at most five of its sources, each url once.
struct Source {
  std::string title, url;
};
std::string answerDigest(const std::string& answer, const std::vector<Source>& sources);
#endif

// The web.search TOOL (CUM-508). Registered UNCONDITIONALLY - whether it is
// listed is the live ToolGate::WebSearchKey gate (nimbus/orch/tool_gates.h), so
// a Tavily key saved after boot makes it callable on the next turn. It used to
// be registered only when a key existed at boot, so a key added later showed
// "verified" while the assistant said it could not search the web. The device
// binds `search` to its key + transport; host tests bind fakes.
struct WebSearchToolDeps {
  std::function<Result(const std::string& query, int maxResults)> search;  // required
  std::function<bool()> overBudget;   // the owner's monthly call cap is reached (nullable)
  std::function<void()> recordCall;   // count one billable search (nullable)
};
void registerWebSearchTool(nimbus::orch::ToolRegistry& reg, const WebSearchToolDeps& deps);
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
// Its handler alone, for a tool of another name (engine 2's web_search).
nimbus::orch::ToolHandler webSearchHandler(const WebSearchToolDeps& deps);
#endif

}  // namespace websearch
}  // namespace agent

#include <ArduinoJson.h>

#include <algorithm>   // std::find - unique sub-agent sources
#include <cstring>
#include <string>

#include "nimbus/harness/output_caps.h"   // max_tokens per round from the output-cap table
#include "nimbus/harness/prompt_layout.h"  // static / summary / per-turn parts
#include "nimbus/harness/providers.h"
#include "nimbus/harness/rate_limit.h"  // 429 -> the quota window that refused (CUM-460)
#include "nimbus/mem_cap.h"       // utf8CapLen: a source's words, cut on a character
#include "nimbus/orch/compact.h"   // ORCH_COMPACT_PROMPT: the fold is a plain completion (CUM-890)
#include "nimbus/orch/connectors_wire.h"  // connector provenance (CUM-536)
#include "nimbus/orch/head_loop.h"    // runHeadLoop - the portable ReAct controller
#include "nimbus/orch/orch_schema.h"  // ORCH_SCHEMA_BODY - the wire contract
#include "nimbus/orch/provider_park.h"  // parkKeyFingerprint - the no-effort memo
#include "nimbus/orch/turn.h"         // leadingJsonObject - the shared whole-reply rule
#include "nimbus/orch/token_usage_json.h"  // tokenUsageFromJson - per-round usage
#include "nimbus/orch/seam_meter.h"        // meterSubAnswer - a sub's spend (lane DEF)
#include "nimbus/orch/sub_provenance.h"    // ToolTally - the sub's tools by name (CUM-824)
#include "nimbus/orch/transcript.h"   // Transcript - the canonical turn record (Stage 2)
#include "nimbus/orch/reply_text.h"
#include "chat_loop.h"    // the chat-completions loop wire, shared with the Z.ai head
#include "image_parts.h"   // R1: the turn's photos as image parts of the seeded user message
#include "helper_parts.h"
#include "wire.h"

// Mistral - the PORTABLE wire half of the pre-split
// src/agent/adapters/mistral_adapter.cpp (Stage H). The head turn keeps the
// proven Conversations-API shape with the CANONICAL orch schema (single
// source); the sub-session keeps the synchronous chat/completions +
// result-cache pattern. The hand-rolled SSE/chunked reader was deliberately
// never ported - HTTP/1.0 + Connection: close (in the device transport) gives
// an un-chunked body ArduinoJson can filter-read directly.

namespace agent {
namespace providers {

// Every Mistral request is non-streamed: nothing arrives until the model (and any
// connector the Conversations API runs server-side inside the POST) has finished.
// So the deadline is the whole round, and it sits just past the 60 s at which Mistral's
// own gateway closes the request (kMistralRoundMs, providers.h). tg_poll is not
// watchdog-subscribed, so a bounded wait is safe at any value.
static const uint32_t MISTRAL_TIMEOUT_MS = kMistralRoundMs;
static const char* kMistralHost = "api.mistral.ai";   // mirrors agent_config.h MISTRAL_HOST

// Mistral's Conversations API reserves its built-in connector function names;
// a user tool reusing one 422s the whole request. Rename reserved collisions on
// the wire with a "reg_" prefix (reversible - no registry tool is named reg_*),
// and invert before dispatch. Kept tiny + here so the collision list lives next
// to the wire that hits it. Exposed for the wire test. The reserved set IS the
// provider built-in tool set (one list, shared with connector provenance).
static bool mistralReserved(const std::string& n) {
  return nimbus::orch::isProviderBuiltinTool(n);
}
std::string mistralSafeName(const std::string& n) {  // decl in providers.h
  return mistralReserved(n) ? ("reg_" + n) : n;
}
std::string mistralUnsafeName(const std::string& n) {  // decl in providers.h
  if (n.rfind("reg_", 0) == 0 && mistralReserved(n.substr(4))) return n.substr(4);
  return n;
}

using wire::exchange;
using wire::makeDoc;
using wire::serializeBody;

// A Conversations message.output `content` is a plain string when a schema
// (response_format) pins the output, but an ARRAY of chunks for free-text output
// (the sub-agent case, no schema). Extract the TEXT chunks (a code_interpreter
// run mixes in `tool_file` chunks - those are captured separately, see below).
static std::string mistralOutputContent(ArduinoJson::JsonObjectConst o) {
  ArduinoJson::JsonVariantConst c = o["content"];
  if (c.is<const char*>()) return std::string(c.as<const char*>() ? c.as<const char*>() : "");
  std::string out;
  if (c.is<ArduinoJson::JsonArrayConst>())
    for (ArduinoJson::JsonObjectConst chunk : c.as<ArduinoJson::JsonArrayConst>())
      if (strcmp(chunk["type"] | "", "text") == 0) out += (const char*)(chunk["text"] | "");
  return out;
}

// A sub-agent's reply: the text chunks, plus each web source Mistral attached as a
// tool_reference chunk ({"type":"tool_reference","tool":"web_search","title":..,"url":..}),
// written inline where it was cited: "... 10:00 to 17:00 (source: https://...)". Live
// 27 Oct (unit A): the text-only read dropped every source, so a "name the source of
// each fact" task still came back bare. Unique urls, at most kMaxSubSources. Sub-agent
// replies only: a head turn's message.output is the orch_turn JSON (mistralOutputContent).
constexpr size_t kMaxSubSources = 6;
static std::string mistralSubReplyContent(ArduinoJson::JsonObjectConst o) {
  ArduinoJson::JsonVariantConst c = o["content"];
  if (!c.is<ArduinoJson::JsonArrayConst>()) return mistralOutputContent(o);
  std::string out;
  std::vector<std::string> seen;
  bool open = false;   // a "(source: ..." list is open after the last text
  for (ArduinoJson::JsonObjectConst chunk : c.as<ArduinoJson::JsonArrayConst>()) {
    const char* type = chunk["type"] | "";
    if (strcmp(type, "text") == 0) {
      if (open) out += ")";
      open = false;
      out += (const char*)(chunk["text"] | "");
      continue;
    }
    const std::string url = chunk["url"] | "";
    if (strcmp(type, "tool_reference") != 0 || url.empty() || seen.size() >= kMaxSubSources) continue;
    if (std::find(seen.begin(), seen.end(), url) != seen.end()) continue;
    seen.push_back(url);
    out += open ? ", " : " (source: ";
    out += url;
    open = true;
  }
  if (open) out += ")";
  return out;
}

// Provider-generated file reference (v4.1 code_interpreter capture). A sub-agent
// that runs the Mistral `code_interpreter` and writes a file emits it as a
// `tool_file` chunk inside a message.output `content` ARRAY - VERIFIED live
// 2026-08-08:
//   {"type":"tool_file","tool":"code_interpreter",
//    "file_id":"<uuid>","file_name":"chart.png","file_type":"png"}
// The `file_id` is a durable Files-API object (GET /v1/files/<id>/content streams
// the bytes with the Mistral bearer - see src/agent/adapters/provider_file_fetch),
// so the download key is the id, not the ~1 h signed `file_url` the tool.execution
// entry also carries. The device streams each file to SD and registers it; the
// bytes NEVER ride env.reply. (⚠ As of 2026-08-08 the Conversations API returns
// HTTP 500 when the emitted artifact is a PDF/CSV - images/txt succeed; this
// capture path is type-agnostic and lands a PDF the instant that is fixed.)
struct MistralFileRef {
  std::string id;    // file_id (download key)
  std::string name;  // file_name (carries the extension)
  std::string type;  // file_type ("pdf" / "png" / ...)
};

// Collect the tool_file references from a Conversations response's outputs[]
// (bounded to the ResultEnvelope's artifact capacity). The dispatch filter keeps
// outputs[].content whole, so the tool_file chunks are retained without a schema.
// Returns how many refs were DROPPED past the cap so the caller can say so -
// silence there read as "covered everything" when it hadn't (prism v4.1 #7).
static int mistralParseFileRefs(const JsonDocument& doc,
                                std::vector<MistralFileRef>& out) {
  int dropped = 0;
  for (ArduinoJson::JsonObjectConst o : doc["outputs"].as<ArduinoJson::JsonArrayConst>()) {
    ArduinoJson::JsonVariantConst c = o["content"];
    if (!c.is<ArduinoJson::JsonArrayConst>()) continue;
    for (ArduinoJson::JsonObjectConst chunk : c.as<ArduinoJson::JsonArrayConst>()) {
      if (strcmp(chunk["type"] | "", "tool_file") != 0) continue;
      const char* id = chunk["file_id"] | "";
      if (!id[0]) continue;
      if ((int)out.size() >= nimbus::orch::kMaxArtifacts) { dropped++; continue; }
      MistralFileRef fr;
      fr.id = id;
      fr.name = chunk["file_name"] | "";
      fr.type = chunk["file_type"] | "";
      out.push_back(std::move(fr));
    }
  }
  return dropped;
}

// One HTTPS exchange with api.mistral.ai (filter-parsed JSON reply).
// `quotaHeaders`, when set, receives the x-ratelimit-* headers of an error response.
static int mistralRequest(const ProviderDeps& pd, const char* method, const std::string& path,
                          std::string body, JsonDocument& doc, const JsonDocument& filter,
                          uint32_t timeoutMs = MISTRAL_TIMEOUT_MS,
                          HeaderList* quotaHeaders = nullptr,
                          const BodySplices* splices = nullptr) {
  std::vector<std::pair<std::string, std::string>> headers = {
      {"Authorization", "Bearer " + (pd.key ? pd.key("mistral") : std::string())},
      {"Content-Type", "application/json"},
  };
  // Cumulo head: reroute through /router/mistral with the cumulo key (no-op on a
  // direct pd).
  wire::UpstreamReq req{kMistralHost, 443, true, path, std::move(headers)};
  wire::applyRouter(pd, "mistral", req);
  return exchange(pd, req.host.c_str(), req.port, req.tls, method, req.path,
                  std::move(req.headers), std::move(body), timeoutMs, doc, filter, quotaHeaders, splices);
}

// "<what> HTTP <code>[ [rl:<window>]][: <provider message>]". On a 429 the quota
// window that refused rides along as a tag, read from the x-ratelimit-* headers:
// Mistral's body reads the same for a per-minute limit, a spent daily connector
// quota and a plan that allows 0 requests, so only the headers can tell the
// engine's reply which one it was (CUM-460).
static std::string mistralHttpErr(const char* what, int code, const HeaderList& quota,
                                  const std::string& msg) {
  std::string e = std::string(what) + " HTTP " + std::to_string(code);
  const std::string tag = code == 429 ? rateLimitTag(rateLimitFromHeaders(quota)) : std::string();
  if (!tag.empty()) e += " " + tag;
  if (!msg.empty()) e += ": " + wire::oneLine(msg);
  return e;
}

// The provider's error text from EVERY body shape Mistral answers with (all
// recorded live, 18 Oct): {"message":"Invalid model: ..."}; a 422's
// {"message":{"detail":[{"msg":...}]}} (message is an OBJECT); {"detail":"There
// was an error parsing the body"} (detail is a STRING - the invalid-UTF-8 400 that
// logged as a bare "chat HTTP 400"); {"detail":[{"msg":...}]}; and an
// OpenAI-style {"error":{"message":...}}. "" when none carries text.
static std::string mistralDetailText(JsonVariantConst d) {
  if (d.is<const char*>()) return d.as<const char*>();
  if (d.is<JsonArrayConst>()) {
    std::string out;
    for (JsonVariantConst e : d.as<JsonArrayConst>()) {
      const char* m = e["msg"] | "";
      if (*m) out += (out.empty() ? "" : "; ") + std::string(m);
      if (out.size() > 200) break;
    }
    return out;
  }
  return "";
}
static std::string mistralErrText(const JsonDocument& doc) {
  JsonVariantConst msg = doc["message"];
  if (msg.is<const char*>() && *msg.as<const char*>()) return msg.as<const char*>();
  std::string t = mistralDetailText(msg["detail"]);
  if (t.empty()) t = mistralDetailText(doc["detail"]);
  if (t.empty()) t = doc["error"]["message"] | "";
  if (t.empty() && doc["error"].is<const char*>()) t = doc["error"].as<const char*>();
  return t;
}
// The error fields every Mistral filter keeps, whatever their shape.
static void keepMistralError(JsonDocument& filter) {
  filter["message"] = true;
  filter["detail"] = true;
  filter["error"] = true;
  filter["type"] = true;
  filter["code"] = true;
}

// ---- head turn (Conversations API + canonical schema) -----------------------

// Drop every "description" from a schema node: the field docs already ride the
// prompt (ORCH_FIELD_DOCS, from the same macros), so only the shapes are needed.
// (The same reduction the Anthropic wire applies to fit its grammar budget.)
static void mistralStripDescriptions(ArduinoJson::JsonVariant v) {
  if (v.is<ArduinoJson::JsonObject>()) {
    ArduinoJson::JsonObject o = v.as<ArduinoJson::JsonObject>();
    o.remove("description");
    for (ArduinoJson::JsonPair kv : o) mistralStripDescriptions(kv.value());
  } else if (v.is<ArduinoJson::JsonArray>()) {
    for (ArduinoJson::JsonVariant e : v.as<ArduinoJson::JsonArray>()) mistralStripDescriptions(e);
  }
}

// ---- multi-turn tool-use loop (ReAct) ---------------------------------------
// Stage 2 phase 4: the loop runs on STATELESS /v1/chat/completions - messages[]
// is rendered from the device-owned canonical transcript every round (the same
// pattern as the Anthropic and OpenAI loops), so a mid-turn provider switch can
// carry the turn over. The single-shot path (with the Studio built-in
// connectors) stays on /v1/conversations, untouched. The turn's `memory` field
// still carries cross-turn state.

// Chat-completions REQUIRES tool_call ids of exactly 9 alphanumerics. Mistral's
// own ids satisfy it; a FOREIGN id (an Anthropic toolu_… or OpenAI call_… id in
// a transcript carried over by a mid-turn failover) must be normalized - a
// deterministic 9-char digest, applied consistently to the assistant tool_calls
// and their paired tool messages within the render.
std::string mistralCallId(const std::string& id) {
  if (id.size() == 9) {
    bool ok = true;
    for (char c : id)
      if (!isalnum((unsigned char)c)) { ok = false; break; }
    if (ok) return id;
  }
  static const char* kAl = "abcdefghijklmnopqrstuvwxyz0123456789";
  uint32_t h = 2166136261u;                      // FNV-1a
  for (char c : id) { h ^= (uint8_t)c; h *= 16777619u; }
  std::string out(9, 'a');
  for (int i = 0; i < 9; i++) { out[i] = kAl[h % 36]; h /= 36; h = h * 31 + 7; }
  return out;
}

static const ChatDialect kMistralDialect{mistralCallId, mistralSafeName, mistralUnsafeName};

void chatRoundFilter(JsonDocument& filter) {
  JsonObject ch = filter["choices"].add<JsonObject>();
  ch["finish_reason"] = true;                      // the completeness gate
  JsonObject msg = ch["message"].to<JsonObject>();
  msg["content"] = true;
  JsonObject tcf = msg["tool_calls"].add<JsonObject>();
  tcf["id"] = true;
  tcf["function"]["name"] = true;
  tcf["function"]["arguments"] = true;
  filter["usage"] = true;   // whole usage object -> per-round token accounting
  filter["model"] = true;   // served model echo -> fallback disclosure (CUM-236)
}

// Render the chat-completions messages[] from the canonical transcript:
// system (per-round instructions), the user seed, then per tool-carrying round
// an assistant message ({content?, tool_calls[]}) answered by role:"tool"
// messages. Prose-only rounds are not replayed. Registry names ride the wire
// through mistralSafeName (the reserved-name rename, inverted on dispatch).
// R1: an image.look result that shows an earlier photo again is followed, after the
// round's tool messages, by one user message carrying the photo when this host sees
// images (a user message after tool messages is accepted: probed live 27 Oct on
// mistral-small-latest and mistral-large-latest); a blind host reads a caption's
// answer in the tool message instead.
// The system message, the history messages and the turn's seeded user message.
static void renderChatHead(const ChatRender& r, ArduinoJson::JsonArray msgs) {
  using Kind = nimbus::orch::TranscriptItem::Kind;
  {
    JsonObject s = msgs.add<JsonObject>();
    s["role"] = "system";
    wire::putFieldStr(s["content"], r.parts ? (r.parts->stat + r.parts->shelf) : r.sysText, "the system prompt");
  }
  // R3: the history as real messages between the system and this turn's own
  // (Mistral caches a matching prefix on its own; the API refuses an empty
  // text, so an empty history message carries a placeholder).
  if (r.parts) {
    for (const layout::Msg& m : r.parts->history) {
      JsonObject o = msgs.add<JsonObject>();
      o["role"] = m.user ? "user" : "assistant";
      wire::putFieldStr(o["content"], m.text.empty() ? "(empty)" : m.text, "a history message");
    }
  }
  for (const auto& it : r.tr.entries()) {
    if (it.kind != Kind::User) continue;
    JsonObject u = msgs.add<JsonObject>();
    u["role"] = "user";
    // A request that does not show the turn's photos reads their machine
    // transcriptions in place of their labels (R1).
    wire::putFieldStr(u["content"], imageparts::userText(r.tr, it.text, r.showingImages), "the user message");
    break;
  }
}

// One tool-carrying round: the assistant message with its calls, then the tool messages.
static void renderChatRound(const ChatRender& r, ArduinoJson::JsonArray msgs, imageparts::LookRender& looks,
                            const std::string& prose, const std::vector<size_t>& calls,
                            const std::vector<size_t>& results) {
  const auto& e = r.tr.entries();
  JsonObject a = msgs.add<JsonObject>();
  a["role"] = "assistant";
  wire::putModelStr(a["content"], prose, "replayed prose");   // "" is valid alongside tool_calls
  JsonArray tc = a["tool_calls"].to<JsonArray>();
  for (size_t ci : calls) {
    JsonObject t = tc.add<JsonObject>();
    t["id"]   = r.dialect.callId(e[ci].id);
    t["type"] = "function";
    JsonObject fn = t["function"].to<JsonObject>();
    fn["name"]      = r.dialect.wireName(e[ci].name);
    wire::putModelStr(fn["arguments"], e[ci].text, e[ci].name.c_str());
  }
  for (size_t ri : results) {
    JsonObject m = msgs.add<JsonObject>();
    m["role"]         = "tool";
    m["tool_call_id"] = r.dialect.callId(e[ri].id);
    m["name"]         = r.dialect.wireName(e[ri].name);
    std::string lookWords;
    size_t j = 0;
    if (looks.render(e[ri], lookWords, j) != imageparts::LookRender::Show::NotALook) {
      wire::putModelStr(m["content"], lookWords, e[ri].name.c_str());
      continue;
    }
    wire::putModelStr(m["content"], e[ri].isError ? (std::string("ERROR: ") + e[ri].text) : e[ri].text,
                      e[ri].name.c_str());
  }
  looks.putMessage(msgs);
}

void renderChatMessages(const ChatRender& r, ArduinoJson::JsonArray msgs) {
  namespace orch = nimbus::orch;
  using Kind = orch::TranscriptItem::Kind;
  renderChatHead(r, msgs);
  const auto& e = r.tr.entries();
  imageparts::LookRender looks(r.tr, r.sees, imageparts::Dialect::MistralChat);
  size_t i = 0;
  while (i < e.size()) {
    if (e[i].kind == Kind::User) { i++; continue; }
    const int round = e[i].round;
    std::string prose;
    std::vector<size_t> calls, results;
    for (; i < e.size() && e[i].kind != Kind::User && e[i].round == round; i++) {
      switch (e[i].kind) {
        case Kind::AssistantText:
          if (!prose.empty()) prose += "\n";
          prose += e[i].text;
          break;
        case Kind::ToolUse:    calls.push_back(i);   break;
        case Kind::ToolResult: results.push_back(i); break;
        default: break;
      }
    }
    if (!calls.empty()) renderChatRound(r, msgs, looks, prose, calls, results);
  }
}

// One loop request body. Tools re-sent every round (stateless): orch_turn (the
// terminal) + the registry specs. NO Studio built-ins on loop turns (they forbid
// tool_choice forcing - verified live 2026-07-11); the registry's web.search
// covers it. max_tokens comes from the output-cap table: an unbounded round's
// latency had no ceiling but the socket clock.
struct MisLoopReq {
  const layout::PromptParts* round;   // this round's prompt parts (prompt_layout.h)
  const HeadTools* ht;
  bool allowTools;
  uint32_t maxTokens;
  const char* effort;   // reasoning_effort ("" = the field is not sent)
  nimbus::orch::TurnImages* imgs;   // R1: the photos this request shows (nullptr = blind)
  BodySplices* splices;             // where their bytes are spliced in at send time
  bool sees = false;                // image.look's photos ride this request (the host sees)
  size_t textBudget = kWireBodyMax; // the request's own budget, less a photo round's share
};

// CUM-616: a model the table says reasons but that refused reasoning_effort (400
// code 3051 "reasoning_effort is not enabled for this model"; Mistral documents a 422
// for a bad value) is remembered for this boot, so later rounds do not pay the
// refusal again. Bounded; RAM only. A model is kept as its 32-bit fingerprint (16 B of
// internal RAM, not 192 B of names; parkKeyFingerprint is a plain FNV-1a string hash,
// nothing key-specific): a collision only means one more model skips the field, which
// every model did before CUM-616.
namespace {
uint32_t g_misNoEffort[4] = {};
bool misEffortRefusedBefore(const std::string& model) {
  const uint32_t fp = nimbus::orch::parkKeyFingerprint(model);
  for (uint32_t m : g_misNoEffort)
    if (m && m == fp) return true;
  return false;
}
void misRememberNoEffort(const std::string& model) {
  if (model.empty() || misEffortRefusedBefore(model)) return;
  static size_t next = 0;
  g_misNoEffort[next++ % 4] = nimbus::orch::parkKeyFingerprint(model);
}
// A refusal of the reasoning_effort field itself: retried once without it.
bool misRefusedEffort(int code, const std::string& text) {
  return (code == 400 || code == 422) &&
         (text.find("reasoning_effort") != std::string::npos || text.find("3051") != std::string::npos);
}

// The builtin-connectors refusal (mistral-large-4-0, 31 Oct: every conversations
// turn died "Model ... does not support builtin connectors" - the fold retried it
// in a loop). The turn's own tools are client-side and unaffected; only the
// server-side builtins are dropped. Remembered per model like the effort refusal.
uint32_t g_misNoConnectors[4] = {};
bool misConnectorsRefusedBefore(const std::string& model) {
  const uint32_t fp = nimbus::orch::parkKeyFingerprint(model);
  for (uint32_t m : g_misNoConnectors)
    if (m && m == fp) return true;
  return false;
}
void misRememberNoConnectors(const std::string& model) {
  if (model.empty() || misConnectorsRefusedBefore(model)) return;
  static size_t next = 0;
  g_misNoConnectors[next++ % 4] = nimbus::orch::parkKeyFingerprint(model);
}
bool misRefusedConnectors(int code, const std::string& text) {
  return (code == 400 || code == 422) && text.find("builtin connectors") != std::string::npos;
}
}  // namespace
// The chat-completions tools array: orch_turn first (shapes only, F6c - the
// field docs ride the prompt), then every registry tool under its safe name.
bool putChatTools(const ProviderDeps& pd, JsonArray tools, const agent::HeadTools* ht,
                  const ChatDialect& dialect, bool onlyFinal, std::string& err) {
  {
    JsonObject ot = tools.add<JsonObject>();
    ot["type"] = "function";
    JsonObject fn = ot["function"].to<JsonObject>();
    fn["name"]        = "orch_turn";
    fn["description"] = "Return your COMPLETE orchestrator turn. This is your FINAL "
                        "answer and ENDS the turn - call it once you have everything.";
    JsonDocument sd = makeDoc(pd);
    if (deserializeJson(sd, nimbus::orch::ORCH_SCHEMA_BODY, DeserializationOption::NestingLimit(16))) {
      err = "schema parse";
      return false;
    }
    mistralStripDescriptions(sd.as<ArduinoJson::JsonVariant>());
    fn["parameters"] = sd;
  }
  if (onlyFinal) return true;
  for (const auto& sp : ht->specs) {
    JsonObject t = tools.add<JsonObject>();
    t["type"] = "function";
    JsonObject fn = t["function"].to<JsonObject>();
    // Mistral keeps its reserved-name rename on chat-completions for one consistent
    // wire (the dialect inverts it before dispatch).
    fn["name"] = dialect.wireName(sp.name);
    fn["description"] = sp.description;
    JsonDocument ssd = makeDoc(pd);
    if (deserializeJson(ssd, sp.schemaJson, DeserializationOption::NestingLimit(16)) ==
        DeserializationError::Ok)
      fn["parameters"] = ssd;
    else
      fn["parameters"].to<JsonObject>();
  }
  return true;
}

// The SEEDED user message (the turn's own, after the history): the per-turn
// block leads it and the photos ride it. Index, not "first user": the history
// messages are users too.
bool seedChatUserMessage(JsonArray msgs, const layout::PromptParts& p, nimbus::orch::TurnImages* imgs,
                         std::string& err) {
  const size_t seedIdx = 1 + (p.split ? p.history.size() : 0);
  if (msgs.size() <= seedIdx || strcmp(msgs[seedIdx]["role"] | "", "user")) return true;
  JsonObject m = msgs[seedIdx];
  if (p.split) {
    // A head turn's seed over flatPromptBudget(): refused with its own wording, so the loop
    // gives up what the message holds (wire_budget.h seedWithinBudget).
    const std::string seed = layout::userWithDynamic(p, m["content"] | "");
    if (!wire::seedWithinBudget(seed, err)) return false;
    wire::putFieldStr(m["content"], seed, "the user message");
  }
  if (imgs) imageparts::putParts(m, *imgs, imageparts::Dialect::MistralChat);
  return true;
}

static bool misLoopBody(const ProviderDeps& pd, const nimbus::orch::Transcript& tr, const MisLoopReq& a,
                        std::string& body, std::string& err) {
  JsonDocument req = makeDoc(pd);
  req["model"] = pd.orchModel ? pd.orchModel("mistral") : std::string();
  if (a.maxTokens) req["max_tokens"] = a.maxTokens;
  if (a.effort && *a.effort) req["reasoning_effort"] = a.effort;
  {
    JsonArray msgs = req["messages"].to<JsonArray>();
    // A split prompt (prompt_layout.h): the system message is the static block
    // plus the shelf, then the history messages, and the per-turn block leads
    // the user seed. R3: prompt_cache_key keeps one chat's turns on one cache.
    const layout::PromptParts& p = *a.round;
    layout::putCacheKey(req.as<ArduinoJson::JsonObject>(), p);
    const std::string sysText = p.stat + p.shelf;
    renderChatMessages(ChatRender{tr, sysText, a.imgs != nullptr, p.split ? &p : nullptr, a.sees, kMistralDialect}, msgs);
    if (!seedChatUserMessage(msgs, p, a.imgs, err)) return false;
  }
  if (!putChatTools(pd, req["tools"].to<JsonArray>(), a.ht, kMistralDialect, false, err)) return false;
  if (a.allowTools && a.ht->cfg.proseIsReply) {
    // RB-Q4b: on a person's turn an answer in prose is the reply (misProseIsTheReply), so a tool round does not
    // force a tool. Under "any" mistral-medium wrote its answer into a tool call's name, made needless calc calls
    // and put text beside orch_turn (RB-R1's candidate run: tool calls a turn 1.09 against the loop's 0.46).
    req["tool_choice"] = "auto";
  } else if (a.allowTools) {
    // "any": chat-completions' force-a-tool value (the Conversations API's
    // "required" dialect does NOT apply here). The model must call SOME tool
    // every round; orch_turn is the only exit. Unattended turns and the dream keep it.
    req["tool_choice"] = "any";
  } else {
    // Forced final: chat-completions DOES accept the named-function object
    // (the Conversations API 422'd on it - that limitation was conversations-
    // specific). Pin the terminal directly.
    JsonObject tc = req["tool_choice"].to<JsonObject>();
    tc["type"] = "function";
    tc["function"]["name"] = "orch_turn";
  }
  if (!wire::serializeChecked(req, body, err)) return false;
  if (!bodyWithinBudget(body, a.textBudget, err)) return false;   // this request's own budget, before the photo splice
  return imageparts::spliceAll(body, a.sees ? tr.images() : nullptr, a.imgs != nullptr, *a.splices, err);
}

// Read one chat-completions reply into `out`. Returns false when the reply is cut
// (finish_reason "length" / "model_length", or a tool call whose arguments do not
// parse as JSON - a cut argument string must never be dispatched or become the turn).
// These heads' schema is advisory, and a model can send an orch_turn with no reply field
// (glm-5.3, parity eval 1 Nov). The parser reads that as unusable and the owner hears
// "nothing in it was carried out" after a tool already saved the file. It is an empty reply,
// which has its own honest path (the final-answer check, then kEmptyAnswer).
static std::string withReplyField(const std::string& args) {
  JsonDocument d;
  if (deserializeJson(d, args, DeserializationOption::NestingLimit(16)) || !d.is<JsonObject>() ||
      d["reply"].is<const char*>())
    return args;
  d["reply"] = "";
  return serializeBody(d);
}

// RB-Q4b: on a person's turn (proseIsReply) a tool round answered in text that finished normally IS the reply, as
// on the Anthropic wire (RB-Q4): requests = tool rounds + 1. On the forced final round it is the reply on any turn. Text that is only white space, a round cut at the
// length limit (readChatRound already failed it), a round that only thought, and every round of an unattended turn
// stay a stall.
static void misProseIsTheReply(const JsonDocument& resp, bool allowTools, bool proseIsReply,
                               nimbus::orch::HeadStep& out) {
  // The forced final round takes a text answer on every turn, as the Anthropic wire does: there is no later round
  // to ask, and refusing it ended the turn with "tool budget reached without a final answer".
  if ((allowTools && !proseIsReply) || out.finished || !out.toolCalls.empty()) return;
  if (out.text.find_first_not_of(" \t\r\n") == std::string::npos) return;
  if (std::strcmp(resp["choices"][0]["finish_reason"] | "", "stop") != 0) return;
  // A text that is one whole turn object runs as that turn, as on the Z.ai wire (zaiFinishFromText), so the
  // final-answer checks see it as one; anything else is prose and only ever the reply.
  bool whole = false;
  const std::string obj = nimbus::orch::leadingJsonObject(out.text, &whole);
  out.finished = true;
  out.prose = !whole;
  out.finalTurn = whole ? obj : out.text;
  hlog::logf("orchTurn(mistral-loop): round answered in %s (%u B), the reply", whole ? "a turn object" : "prose",
             (unsigned)out.text.size());
}

// A long answer in the round's text, with only a pointer or a digest of it in orch_turn:
// Large 4 wrote a whole guide there and "written out in full above" in reply, and the owner
// got no guide, because only the reply is delivered (parity eval, 2 Nov). Text this long and
// at least twice the reply is the answer; shorter text is a remark on the way to one.
static std::string withLongProseAsReply(const std::string& turn, const std::string& prose) {
  static constexpr size_t kAnswerBytes = 1200;
  if (prose.size() < kAnswerBytes) return turn;
  JsonDocument d;
  if (deserializeJson(d, turn, DeserializationOption::NestingLimit(16)) || !d.is<JsonObject>()) return turn;
  if (std::strlen(d["reply"] | "") * 2 > prose.size()) return turn;
  hlog::logf("orchTurn: the round's text (%u B) is the answer, not the reply (%u B)", (unsigned)prose.size(),
             (unsigned)std::strlen(d["reply"] | ""));
  d["reply"] = prose;
  return serializeBody(d);
}

// A tool call's arguments arrive as a JSON string or an object: normalized to a string.
static std::string chatToolArgs(JsonObjectConst call) {
  if (call["function"]["arguments"].is<const char*>()) return call["function"]["arguments"].as<const char*>();
  std::string args;
  serializeJson(call["function"]["arguments"], args);
  return args;
}

bool readChatRound(const JsonDocument& resp, nimbus::orch::HeadStep& out, std::string& cutWhy,
                   const ChatDialect& dialect) {
  JsonObjectConst m = resp["choices"][0]["message"].as<JsonObjectConst>();
  const std::string fr = resp["choices"][0]["finish_reason"] | "";
  if (fr == "length" || fr == "model_length") cutWhy = fr;
  // A reasoning model's content may be a chunk list (thinking, then text).
  const std::string prose = nimbus::orch::chatContentText(m["content"]);
  if (!prose.empty()) out.text = prose;
  for (JsonObjectConst t : m["tool_calls"].as<JsonArrayConst>()) {
    const char* nm = t["function"]["name"] | "";
    const std::string args = chatToolArgs(t);
    JsonDocument probe;
    if (!args.empty() && args != "null" && deserializeJson(probe, args) != DeserializationError::Ok &&
        cutWhy.empty())
      cutWhy = "arguments";
    if (!strcmp(nm, "orch_turn")) {
      // CUM-506: keep scanning - calls batched after the final orch_turn are
      // side effects too (the controller runs them before accepting it).
      if (!out.finished) {
        out.finished  = true;
        out.finalTurn = withReplyField(args);
      }
      continue;
    }
    nimbus::orch::HeadToolCall call;
    call.id       = t["id"] | "";
    call.name     = dialect.registryName(nm);   // invert any rename on the wire
    call.argsJson = (args.length() && args != "null") ? args : "{}";
    out.toolCalls.push_back(call);
  }
  if (out.finished && cutWhy.empty()) out.finalTurn = withLongProseAsReply(out.finalTurn, prose);
  return cutWhy.empty();
}

// STEP FACTORY (Stage 2 phase 5): one Mistral chat-completions model turn
// against the shared canonical transcript. Same lifetime contract as
// antLoopStep - `ht`/`usage`/`tr` by reference, the split `instructions` copied.
nimbus::orch::HeadStepFn misLoopStep(const ProviderDeps& pd,
                                     const std::string& instructions,
                                     const HeadTools& ht,
                                     nimbus::orch::TokenUsage* usage,
                                     nimbus::orch::Transcript& tr) {
  namespace orch = nimbus::orch;
  // The replayed tool results a round keeps: the derived replay of the round's own
  // budget, never under v5.1.1's 24 KB (the measured wire-ceiling bound).
  constexpr size_t kReplayFloorBytes = 24576;

  // The static, summary and dynamic parts, split once per turn (prompt_layout.h)
  // from the prompt repaired to valid UTF-8 (wire.h: repaired, never clipped).
  std::string sys;
  wire::putFieldStr(sys, instructions, "the system prompt");
  const layout::PromptParts parts = layout::split(sys);

  return [&ht, usage, &tr, pd, parts](
             bool allowTools,
             const std::vector<orch::HeadToolResult>& prior,
             uint32_t budgetMs,
             const std::string& capReason) -> orch::HeadStep {
    namespace orch = nimbus::orch;
    (void)prior;   // the transcript already carries every result
    orch::HeadStep out;
    wire::lastExchange() = wire::LastExchange{};   // a step refused before the wire inherits nothing
    // F25 + the one time policy: this round's socket timeout is the turn's
    // remaining budget, at most Mistral's round ceiling (and the router's, routed).
    const bool routed = wire::routedDeps(pd);
    const uint32_t roundMs = wire::clampRoundMs(budgetMs, wire::headCeilingMs(routed, kMistralRoundMs));
    const std::string model = pd.orchModel ? pd.orchModel("mistral") : std::string();
    // This round's own budget: the host and model that send it (a step-down or a
    // failover to a smaller budget refuses an oversize round here, before the send).
    const std::unique_ptr<const wire::RoundBudget> rbBox = wire::newRoundBudget(pd, "mistral", model, routed);
    const wire::RoundBudget& rb = *rbBox;
    const size_t replay = wire::replayBytesFor(rb, kReplayFloorBytes);
    if (tr.toolBytes() > replay) tr.trimToolOutputs(replay);
    const RoundKind kind = allowTools ? RoundKind::ToolRound : RoundKind::FinalRound;
    OutputCap cap = tableCap("mistral", model, kind);   // the table's, until the load is known
    // Final-round notice when a cap forced this tool-less round (wire.h). It
    // rides the per-turn part, so the system message stays a cached prefix.
    layout::PromptParts round = parts;
    std::string& tail = round.split ? round.dyn : round.stat;
    tail = wire::roundInstructions(tail, capReason);

    JsonDocument filter;
    chatRoundFilter(filter);
    keepMistralError(filter);   // every error-envelope shape (message, detail, error)

    bool effortRetried = false;   // the one retry without reasoning_effort (CUM-616)
    // R1: the photos ride the seeded user message when this model takes images and
    // no provider refused them this turn (inline data URLs, spliced at send time).
    orch::TurnImages* imgs = imageparts::shown(tr, "mistral", model);
    bool sees = imageparts::sees(tr, "mistral", model);   // image.look's photos too
    for (int attempt = 0; attempt < 2; ++attempt) {
      out = orch::HeadStep();
      const uint32_t photoTok = imageparts::photoTokens(tr.images(), imgs != nullptr, sees,
                                                        imageparts::Dialect::MistralChat);
      std::string body;
      BodySplices splices;
      MisLoopReq req{&round, &ht, allowTools, 0, "", imgs, &splices, sees,
                     imageparts::photoTextBudget(rb.budget, photoTok)};
      auto build = [&](uint32_t maxTokens, const char* effort) {
        body.clear();
        splices.clear();
        req.maxTokens = maxTokens;
        req.effort = misEffortRefusedBefore(model) ? "" : effort;
        return misLoopBody(pd, tr, req, body, out.error);
      };
      bool built = build(attempt ? cap.retryTokens : cap.maxTokens, attempt ? cap.retryEffort : cap.effort);
      if (built && attempt == 0) {
        // The load is known: a photo round that cannot carry a final answer inside the
        // window is refused (the loop gives up older history, then reads the photos as
        // text), and the cap that fits the load replaces the table's.
        built = wire::fitRoundToLoad(wire::RoundFitIn{rb, kind, roundMs, photoTok, req.textBudget, true}, body,
                                     splices, cap, out.error);
        req.maxTokens = cap.maxTokens;
      }
      if (!built) {
        out.ok = false;
        out.kind = orch::StepErr::BadRequest;
        return out;
      }
      const uint32_t maxTokens = req.maxTokens;
      const char* effort = req.effort;
      const size_t textBytes = body.size();
      JsonDocument resp = makeDoc(pd);
      HeaderList quota;
      const uint32_t t0 = pd.nowMs ? pd.nowMs() : 0;
      int code = mistralRequest(pd, "POST", "/v1/chat/completions", std::move(body),
                                resp, filter, roundMs, &quota, splices.empty() ? nullptr : &splices);
      if (code <= 0) { wire::transportFailure(pd, t0, roundMs, out); return out; }
      if (code != 200 && !splices.empty() && imageparts::refusedImages(code, mistralErrText(resp)) &&
          imageparts::rejectAndRetry(tr.images(), "orchTurn(mistral-loop)", code, "mistral")) {
        imgs = nullptr;   // this round again, reading the transcriptions (and the rest of the turn)
        sees = false;
        --attempt;
        continue;
      }
      imageparts::noteSent(imgs, code);   // a 2xx: the head has seen the turn's photos
      if (code != 200 && *effort && !effortRetried &&
          misRefusedEffort(code, mistralErrText(resp) + " " + (const char*)(resp["code"] | ""))) {
        hlog::logf("orchTurn(mistral-loop): %s refused reasoning_effort (HTTP %d) - one retry without it",
                   model.c_str(), code);
        misRememberNoEffort(model);
        effortRetried = true;
        --attempt;   // the same attempt again, without the field
        continue;
      }
      if (code != 200) {
        const std::string em = mistralErrText(resp);
        const std::string e = mistralHttpErr("chat", code, quota, em);
        wire::httpFailure(out, code, e,
                          e + " " + (const char*)(resp["type"] | "") + " " + (const char*)(resp["code"] | ""));
        hlog::logf("orchTurn(mistral-loop): %s", e.c_str());
        return out;
      }
      wire::addRoundUsage(resp["usage"].as<ArduinoJson::JsonObjectConst>(), usage, rb, textBytes, photoTok);
      orch::captureServedModel(usage, resp.as<ArduinoJson::JsonVariantConst>());
      std::string cutWhy;
      if (readChatRound(resp, out, cutWhy, kMistralDialect)) {   // finished, a tool round, or prose
        misProseIsTheReply(resp, allowTools, ht.cfg.proseIsReply, out);
        return out;
      }
      if (attempt == 0 && cap.hasRetry()) {
        hlog::logf("orchTurn(mistral-loop): cut (%s) at %u tokens - one retry with %u",
                   cutWhy.c_str(), (unsigned)maxTokens, (unsigned)cap.retryTokens);
        continue;
      }
      wire::cutFailure(out, cutWhy, maxTokens);
      return out;
    }
    return out;   // not reached: the second attempt always returns
  };
}

static bool runMistralLoop(const ProviderDeps& pd, std::string& convId,
                           const std::string& instructions, const std::string& inputs,
                           std::string& outJson, std::string& err, const HeadTools& ht,
                           nimbus::orch::TokenUsage* usage) {
  const HostLoop loop{pd, ht, "orchTurn(mistral-loop)", "mistral",
                      [&](const std::string& ins, nimbus::orch::Transcript& tr) {
                        return misLoopStep(pd, ins, ht, usage, tr);
                      }};
  const bool ok = runHostLoop(loop, instructions, inputs, outJson, err);
  if (ok) convId = "chat";   // stateless marker - the device owns the turn's state
  return ok;
}

// ---- the schema-less head shape (a Studio connector is attached) -------------
// Measured live 2026-09-27 (CUM-460): a Conversations call carrying a Studio
// connector AND the strict orch_turn response_format never answers - the stream is
// closed at the 60 s deadline, 3 of 3, also with short instructions - while the
// same call without the response_format returns in 5.5 s with the connector run
// and its real result. So a head turn that carries a Studio connector sends no
// response_format and ASKS for the orch_turn object in its instructions instead
// (the one place this adapter asks for JSON in prose: the structured mode is
// exactly what hangs), then reads the reply leniently - the orch_turn object when
// the whole reply is one, else the whole text as the reply, the way a sub-agent's
// free text is read. Built-ins alone (web_search, ...) keep the strict schema:
// only the Studio connector + schema pair was measured to hang. This is the
// smaller of the two honest fixes; the other (route Studio connectors to a spawned
// sub-agent, as nimbusd does) also needs the device catalog to say so.

// The instruction that replaces the response_format on a schema-less turn: the
// same canonical schema (single source, ~3.8 KB without descriptions), as text,
// so item shapes (a mem_write needs `content`, a device action its `type`) are
// still known to the model. "" if the schema cannot be read.
static std::string mistralSchemaLessNote() {
  JsonDocument sd;
  if (deserializeJson(sd, nimbus::orch::ORCH_SCHEMA_BODY, DeserializationOption::NestingLimit(16)))
    return std::string();
  mistralStripDescriptions(sd.as<ArduinoJson::JsonVariant>());
  std::string shapes;
  serializeJson(sd, shapes);   // ArduinoJson 7 REPLACES the target string's content
  return "\n\n[OUTPUT FORMAT] No response format is attached to this turn (connector "
         "tools are live). Answer with ONE JSON object for your orch_turn and nothing "
         "outside it; it must match this JSON schema: " + shapes;
}

// A Studio connector ({type:"connector"}) among the attached tools.
static bool mistralCarriesStudio(const JsonDocument& d) {
  for (JsonObjectConst t : d["tools"].as<JsonArrayConst>())
    if (strcmp(t["type"] | "", "connector") == 0) return true;
  return false;
}

// Whether this head turn carries a Studio connector. A NEW conversation attaches
// the connectors into its body (`body`); a CONTINUED one carries the set pinned at
// its creation, which the current attach reproduces (the attach reads only the
// saved connector set, and the device resets the Mistral conversation on every
// connector save), probed into a scratch doc that is never sent. A model in the
// connectors-refused set carries none - the probe answers honestly false.
static bool mistralHeadCarriesStudio(const ProviderDeps& pd, const std::string& convId,
                                     const std::string& model, const JsonDocument& body) {
  if (misConnectorsRefusedBefore(model)) return false;
  if (convId.empty()) return mistralCarriesStudio(body);
  if (!pd.attachMistral) return false;
  JsonDocument probe;
  pd.attachMistral(probe);
  return mistralCarriesStudio(probe);
}

static const char kSpace[] = " \t\r\n";

// Whether the reply (first non-space at `b`) opens like a JSON object: a brace, or
// a fence whose first line of content starts with one. A fenced table or code is
// prose.
static bool opensLikeJsonObject(const std::string& text, size_t b) {
  if (text[b] == '{') return true;
  if (text.compare(b, 3, "```") != 0) return false;
  const size_t nl = text.find('\n', b);
  const size_t c = nl == std::string::npos ? nl : text.find_first_not_of(kSpace, nl);
  return c != std::string::npos && text[c] == '{';
}

// `json` as an orch_turn with "memory"/"ask" filled in (no longer required by the
// parser since CUM-483, kept for a stable wire shape), or "" when it does not
// parse to an object with a string reply.
static std::string mistralTurnFields(const ProviderDeps& pd, const std::string& json) {
  JsonDocument d = makeDoc(pd);
  if (deserializeJson(d, json, DeserializationOption::NestingLimit(16))) return "";
  if (!d.is<JsonObject>() || !d["reply"].is<const char*>()) return "";
  for (const char* k : {"memory", "ask"})
    if (!d[k].is<const char*>()) d[k] = "";
  return serializeBody(d);
}

// Lenient read of a schema-less head reply. A reply that IS one JSON object (bare
// or fenced) is the turn. A reply that opens like JSON (a brace or a fence) but is
// not a turn passes through untouched for the engine's salvage path, so raw JSON
// never reaches a person. Anything else is prose and only ever the reply - even
// prose that quotes a JSON object: this turn carries connector content (a mail
// body, an issue), and a payload the model merely quotes must never become device
// actions, memory writes or spawns.
static std::string mistralLenientTurn(const ProviderDeps& pd, const std::string& text) {
  // The WHOLE reply must be exactly one object (bare or one fence) - matched to its
  // closing brace, because the JSON parser stops after the first value: a reply
  // that merely STARTS with a turn and goes on (a quoted example, a second fence)
  // is not executed (shared rule: nimbus::orch::leadingJsonObject, CUM-495).
  bool whole = false;
  const std::string obj = nimbus::orch::leadingJsonObject(text, &whole);
  if (whole) {
    const std::string turn = mistralTurnFields(pd, obj);
    return turn.empty() ? text : turn;
  }
  const size_t b = text.find_first_not_of(kSpace);
  if (b == std::string::npos) return "";   // nothing but whitespace
  if (opensLikeJsonObject(text, b)) return text;   // the engine's salvage path
  const size_t e = text.find_last_not_of(kSpace);
  // Visible in /api/log: this turn's reply is the whole answer - no device action,
  // memory write or spawn rode it.
  hlog::logf("orchTurn(mistral): schema-less reply was prose (%u B), delivered as reply only",
             (unsigned)(e - b + 1));
  JsonDocument d = makeDoc(pd);
  d["reply"]  = text.substr(b, e - b + 1);
  d["memory"] = "";
  d["ask"]    = "";
  return serializeBody(d);
}

// The strict orch_turn response_format: the canonical schema (single source) via
// Mistral's response_format json_schema (Nuage's proven envelope shape).
static bool mistralPinTurnSchema(JsonDocument& d) {
  JsonObject rf = d["completion_args"]["response_format"].to<JsonObject>();
  rf["type"] = "json_schema";
  rf["json_schema"]["name"]   = "orch_turn";
  rf["json_schema"]["strict"] = true;
  JsonDocument sd;
  if (deserializeJson(sd, nimbus::orch::ORCH_SCHEMA_BODY,
                      DeserializationOption::NestingLimit(16)))  // schema depth > the default 10
    return false;
  rf["json_schema"]["schema"] = sd;
  return true;
}

// The single-shot head request body. `studio` reports the shape: with a Studio
// connector attached there is no response_format (it is what hangs, above).
struct MistralHeadBody {
  std::string body;
  bool studio = false;
  std::string err;   // set when false is returned
};
static bool mistralHeadBody(const ProviderDeps& pd, const std::string& convId,
                            const std::string& instructions, const std::string& inputs,
                            MistralHeadBody& out) {
  // The flat wire's one instructions string (sent only when a conversation starts): over
  // flatPromptBudget() the request is refused with the size wording, so the turn's give-up
  // order runs (H) and the string is built again; the input gets the same guard.
  if ((convId.empty() && !fieldWithinFlatBudget(instructions, out.err)) || !fieldWithinFlatBudget(inputs, out.err))
    return false;
  JsonDocument d;
  d["store"]  = true;
  wire::putFieldStr(d["inputs"], inputs, "the user message");
  const std::string model = pd.orchModel ? pd.orchModel("mistral") : std::string();
  if (convId.empty()) {                // new conversation: pins model + instructions
    d["model"]        = model;
    wire::putFieldStr(d["instructions"], instructions, "the system prompt");
    // Studio-authenticated built-in connectors (web_search, code_interpreter,
    // ...) pin on conversation creation and run server-side on every turn.
    // A model that refused them earlier (HTTP 400 "does not support builtin
    // connectors") is not asked again - the turn's tools are client-side, so
    // the turn still runs, it just loses the server-side builtins.
    if (pd.attachMistral && !misConnectorsRefusedBefore(model)) pd.attachMistral(d);
  }
  out.studio = mistralHeadCarriesStudio(pd, convId, model, d);
  if (out.studio && convId.empty()) {
    const std::string note = mistralSchemaLessNote();
    if (note.empty()) { out.err = "schema parse"; return false; }
    wire::putFieldStr(d["instructions"], instructions + note, "the system prompt");
  }
  if (!out.studio && !mistralPinTurnSchema(d)) { out.err = "schema parse"; return false; }
  if (!wire::serializeChecked(d, out.body, out.err)) return false;
  const nimbus::orch::RequestBudget b = wireBudgetFor("mistral", model, wire::routedDeps(pd));
  return bodyWithinBudget(out.body, b.wireBodyBytes, out.err);   // this request's own budget
}

// CUM-890: the compaction fold (its instructions ARE ORCH_COMPACT_PROMPT) asks for prose
// and offers no tool. Under the strict orch_turn schema mistral-small-latest filled the
// shape and left reply empty, 2 of 2 live, and mistral-large-4-0 spent 4,194 tokens
// thinking about a 1 KB summary. So the fold is a plain chat completion: no schema, no
// connectors, the table's effort, and its reply IS the summary.
struct FoldRequest {
  const std::string& model;
  const std::string& inputs;
  uint32_t maxTokens;
  const char* effort;
  size_t budget;       // the request's own body budget
  uint32_t roundMs;    // its socket deadline
  bool fit;            // the first attempt: its cap is fitted to the body's load
};
static bool mistralFoldBody(const ProviderDeps& pd, const FoldRequest& f, std::string& body, std::string& err) {
  JsonDocument req = makeDoc(pd);
  req["model"] = f.model;
  if (f.maxTokens) req["max_tokens"] = f.maxTokens;
  if (*f.effort) req["reasoning_effort"] = f.effort;
  JsonArray msgs = req["messages"].to<JsonArray>();
  JsonObject sys = msgs.add<JsonObject>();
  sys["role"] = "system";
  sys["content"] = nimbus::orch::ORCH_COMPACT_PROMPT;
  JsonObject u = msgs.add<JsonObject>();
  u["role"] = "user";
  wire::putFieldStr(u["content"], f.inputs, "the conversation to summarize");
  return wire::serializeChecked(req, body, err) && bodyWithinBudget(body, f.budget, err);
}

static bool isLengthCut(const JsonDocument& resp) {
  const std::string fr = resp["choices"][0]["finish_reason"] | "";
  return fr == "length" || fr == "model_length";
}

// One fold request; the status (0 = no answer, `err` says why).
static int mistralFoldRequest(const ProviderDeps& pd, const FoldRequest& f, std::string body,
                              JsonDocument& resp, HeaderList& quota, std::string& err) {
  JsonDocument filter;
  chatRoundFilter(filter);
  keepMistralError(filter);
  const uint32_t t0 = pd.nowMs ? pd.nowMs() : 0;
  const int code = mistralRequest(pd, "POST", "/v1/chat/completions", std::move(body), resp, filter, f.roundMs, &quota);
  if (code <= 0) err = wire::headTransportError(pd, t0, f.roundMs);
  return code;
}

// One attempt's body, built at the attempt's cap. The first attempt's cap is then fitted
// to the body's load (the table's until the load is known), and a retry steps up from it.
static bool mistralFoldAttemptBody(const ProviderDeps& pd, const wire::RoundBudget& rb, FoldRequest& f,
                                   OutputCap& cap, std::string& body, std::string& err) {
  if (!mistralFoldBody(pd, f, body, err)) return false;
  if (!f.fit) return true;
  BodySplices none;
  if (!wire::fitRoundToLoad(wire::RoundFitIn{rb, RoundKind::Fold, f.roundMs, 0, f.budget, true}, body, none, cap, err))
    return false;
  f.maxTokens = cap.maxTokens;
  return true;
}

static bool foldRefusedEffort(int code, const JsonDocument& resp) {
  return code != 200 && misRefusedEffort(code, mistralErrText(resp) + " " + (const char*)(resp["code"] | ""));
}

static bool mistralFold(const ProviderDeps& pd, const std::string& inputs, std::string& outJson,
                        std::string& err, nimbus::orch::TokenUsage* usage) {
  const std::string model = pd.orchModel ? pd.orchModel("mistral") : std::string();
  // The fold is a round like any other: its own budget, and the cap that fits the fold
  // body's load inside the round (the table's until the load is known).
  const bool routed = wire::routedDeps(pd);
  const uint32_t roundMs = wire::headCeilingMs(routed, kMistralRoundMs);
  const wire::RoundBudget rb = wire::roundBudget(pd, "mistral", model, routed);
  OutputCap cap = tableCap("mistral", model, RoundKind::Fold);   // the table's, until the load is known
  bool effortRetried = false;
  for (int attempt = 0; attempt < 2; ++attempt) {
    FoldRequest f{model, inputs, attempt ? cap.retryTokens : cap.maxTokens,
                  misEffortRefusedBefore(model) ? "" : cap.effort, rb.budget.wireBodyBytes, roundMs, attempt == 0};
    std::string body;
    if (!mistralFoldAttemptBody(pd, rb, f, cap, body, err)) return false;
    const uint32_t maxTokens = f.maxTokens;
    const char* effort = f.effort;
    const size_t textBytes = body.size();
    JsonDocument resp = makeDoc(pd);
    HeaderList quota;
    const int code = mistralFoldRequest(pd, f, std::move(body), resp, quota, err);
    if (code <= 0) return false;
    if (!effortRetried && *effort && foldRefusedEffort(code, resp)) {
      misRememberNoEffort(model);
      effortRetried = true;
      --attempt;
      continue;
    }
    if (code != 200) {
      err = mistralHttpErr("fold", code, quota, mistralErrText(resp));
      hlog::logf("orchTurn(mistral): %s", err.c_str());
      return false;
    }
    wire::addRoundUsage(resp["usage"].as<ArduinoJson::JsonObjectConst>(), usage, rb, textBytes, 0);
    nimbus::orch::captureServedModel(usage, resp.as<ArduinoJson::JsonVariantConst>());
    if (isLengthCut(resp)) {
      if (attempt == 0 && cap.hasRetry()) continue;
      err = "cut at the output limit (" + std::to_string(maxTokens) + " tokens)";
      return false;
    }
    outJson = nimbus::orch::chatContentText(resp["choices"][0]["message"]["content"]);
    if (outJson.empty()) err = "the fold came back with no text";
    return !outJson.empty();
  }
  return false;
}

bool orchTurnMistral(const ProviderDeps& pd, std::string& convId,
                     const std::string& instructions, const std::string& inputs,
                     std::string& outJson, std::string& err,
                     const HeadTools* tools, nimbus::orch::TokenUsage* usage) {
  outJson.clear(); err.clear();
  if (!pd.key || pd.key("mistral").empty()) { err = "no Mistral key"; return false; }
  if (instructions == nimbus::orch::ORCH_COMPACT_PROMPT) return mistralFold(pd, inputs, outJson, err, usage);

  // Multi-turn tool-use loop (opt-in): falls through to the single-shot strict
  // structured turn below when the knob is off or no tools were supplied.
  if (tools && tools->dispatch && pd.toolLoopOn && pd.toolLoopOn())
    return runMistralLoop(pd, convId, instructions, inputs, outJson, err, *tools, usage);

  MistralHeadBody hb;   // hb.studio: a Studio connector rides this turn (the schema-less shape)
  // The Conversations API takes one instructions string: send the layout flat.
  // A single shot shows no photo: the turn's photos read as their transcriptions (R1).
  if (!mistralHeadBody(pd, convId, layout::flat(instructions), imageparts::blindInputs(inputs), hb)) {
    err = hb.err;
    return false;
  }

  JsonDocument filter;
  filter["conversation_id"] = true;
  JsonObject oi = filter["outputs"].add<JsonObject>();
  oi["type"] = true; oi["content"] = true;
  oi["name"] = true;                   // tool.execution: a Studio connector ran (CUM-835)
  keepMistralError(filter);            // every error-envelope shape
  filter["usage"] = true;              // whole usage object -> token accounting
  filter["model"] = true;   // served model echo -> fallback disclosure (CUM-236)

  const std::string path = convId.length()
      ? std::string("/v1/conversations/") + convId
      : std::string("/v1/conversations");
  // The single-shot body's only tools entries are the attach's (builtins ride as
  // their tool type, Studio connectors as "connector"), so a "tools" substring
  // means the connectors rode this request.
  const bool carriesAttachTools = hb.body.find("\"tools\"") != std::string::npos;
  JsonDocument doc = makeDoc(pd);   // response doc -> PSRAM (retained turn content)
  HeaderList quota;
  const uint32_t t0 = pd.nowMs ? pd.nowMs() : 0;
  int code = mistralRequest(pd, "POST", path, std::move(hb.body), doc, filter,
                            MISTRAL_TIMEOUT_MS, &quota);
  if (code <= 0)   { err = wire::headTransportError(pd, t0, MISTRAL_TIMEOUT_MS); return false; }
  if (code == 404 && convId.length()) { convId = ""; err = "conversation gone"; return false; }
  // A model that refuses the builtin connectors (HTTP 400) gets exactly one
  // rebuilt-and-retried request without them: the fold had died here on every
  // turn (mistral-large-4-0, 31 Oct), each failure repeating the same 400.
  if (code != 200 && carriesAttachTools && misRefusedConnectors(code, mistralErrText(doc))) {
    const std::string model = pd.orchModel ? pd.orchModel("mistral") : std::string();
    misRememberNoConnectors(model);
    hlog::logf("orchTurn(mistral): %s refused builtin connectors (HTTP %d) - one retry without them",
               model.c_str(), code);
    if (!mistralHeadBody(pd, convId, layout::flat(instructions), imageparts::blindInputs(inputs), hb)) {
      err = hb.err;
      return false;
    }
    doc = makeDoc(pd);
    code = mistralRequest(pd, "POST", path, std::move(hb.body), doc, filter,
                          MISTRAL_TIMEOUT_MS, &quota);
    if (code <= 0)   { err = wire::headTransportError(pd, t0, MISTRAL_TIMEOUT_MS); return false; }
  }
  if (code != 200) {
    err = mistralHttpErr("conversations", code, quota, mistralErrText(doc));
    hlog::logf("orchTurn(mistral): %s", err.c_str());
    return false;
  }
  if (usage) *usage += nimbus::orch::tokenUsageFromJson(doc["usage"].as<ArduinoJson::JsonObjectConst>());
  nimbus::orch::captureServedModel(usage, doc.as<ArduinoJson::JsonVariantConst>());

  const char* cid = doc["conversation_id"] | "";
  if (cid[0]) convId = cid;
  for (JsonObjectConst o : doc["outputs"].as<JsonArrayConst>()) {
    if (strcmp(o["type"] | "", "message.output") != 0) continue;
    outJson = mistralOutputContent(o);   // string OR array-of-text-chunks
  }
  if (hb.studio) outJson = mistralLenientTurn(pd, outJson);   // no schema pinned it
  if (outJson.length() == 0) { err = "no message.output"; return false; }
  return true;
}

// ---- sub-session: Conversations + connectors, streamed, result cache --------
// Sub-agents run over the Conversations API (not chat/completions) so the owner's
// Studio connectors (Notion/Gmail/Drive/GitHub) ride the call and run server-side
// on lab compute - the point of offloading heavy connector work off the device.
// The response streams off the socket (transport execJson), so a fat connector
// write result never resides whole in RAM. Result is cached; poll() serves Done.

// The no-invention sentence is CUM-536: with a calendar connector attached but
// never called, the sub answered "fetch this week's events" with an invented week.
// The web sentence is CUM-822: a rail and weather lookup searched the attached Notion
// twice and reported "nothing found in Notion", with web_search on the same request.
// The source sentence leads (live 27 Oct: with it at the end, mistral-small subs still
// returned bare facts).
static const char* MISTRAL_AGENT_SYS =
    "You are an autonomous assistant agent. Name the source of each fact. Complete "
    "the user's task fully and reply with the final result only - no preamble. If a "
    "tool or connector you need does not run, fails, or returns nothing, say so "
    "plainly; never invent events, messages, files or other records. Facts from the "
    "public web (weather, travel, news, prices, opening hours) come from the "
    "web_search tool; use a connector (Notion, Gmail, Calendar, Drive) only for the "
    "owner's own data in it.";

namespace {
struct Cached {
  char id[24];
  std::string reply;
  std::vector<MistralFileRef> files;   // v4.1: code_interpreter-produced files
  bool used;
  // Connector provenance (CUM-536) and run counts - copied into the ResultEnvelope at poll.
  uint16_t connectorCalls;
  std::string connectorAsked;
  uint16_t toolRuns;
  uint16_t webRuns;
  std::string toolNames;   // ToolTally::render: the run's tools by name, with counts
};
static Cached s_cache[6];   // == kAgentMaxJobs; sync jobs vacate in seconds

int freeSlot() {
  for (int i = 0; i < 6; i++) if (!s_cache[i].id[0]) return i;
  return -1;
}
int findSlot(const char* id) {
  for (int i = 0; i < 6; i++) if (!strcmp(s_cache[i].id, id)) return i;
  return -1;
}
// A delivered or cancelled slot is free again; a reused one must not inherit
// stale text, file refs or provenance.
void clearSlot(Cached& c) {
  c.id[0] = 0;
  c.reply.clear();
  c.files.clear();
  c.connectorAsked.clear();
  c.connectorCalls = 0;
  c.toolRuns = 0;
  c.webRuns = 0;
  c.toolNames.clear();
}

// CUM-536 connector provenance, decided from the request before the run: the
// Studio connectors that rode it and the one the bare task (never the chat
// [CONTEXT] tail) or the spawn skill asked for.
struct Provenance {
  std::vector<nimbus::orch::AttachedConnector> attached;   // connectors on the request
  std::string askedId;                  // the wire id the task named ("" = none)
  std::string asked;                    // its display name
  std::vector<std::string> builtins;    // built-in tools on the request (web_search, ...)
};
Provenance provenanceOf(const ProviderDeps& pd, const JsonDocument& req, const Directive& d) {
  Provenance p;
  for (JsonObjectConst t : req["tools"].as<JsonArrayConst>()) {
    const char* type = t["type"] | "";
    if (nimbus::orch::isProviderBuiltinTool(type)) p.builtins.push_back(type);
  }
  p.attached = nimbus::orch::mistralAttachedConnectors(req);
  if (p.attached.empty()) return p;
  // The request names a connector only by its wire id, and a custom Studio
  // connector rides by UUID: an identity probe of the same attach (a scratch doc,
  // never sent) adds the device name and type the task would call it by.
  if (pd.attachMistral) {
    JsonDocument probe = makeDoc(pd);
    probe[nimbus::orch::kMistralIdentityProbe] = true;
    pd.attachMistral(probe);
    for (const auto& known : nimbus::orch::mistralAttachedConnectors(probe))
      for (auto& a : p.attached)
        if (a.id == known.id && a.name.empty() && a.type.empty()) {
          a.name = known.name;
          a.type = known.type;
        }
  }
  const char* task = d.task ? d.task : d.instruction;
  p.asked = nimbus::orch::connectorAskedFor(task ? task : "", d.skill ? d.skill : "",
                                            p.attached, &p.askedId);
  return p;
}

// CUM-822: a spawn whose skill is Mistral's web search is a public-web lookup. Live on
// unit A (27 Oct) a mistral-small sub told "use the web_search tool" still called the
// attached Notion once beside two searches, so such a sub carries the built-ins plus only
// the Studio connector its task asks for (`keepId`, connectorAskedFor: "my calendar events
// and the weather" keeps the calendar, and the CUM-536 not-called check still applies to
// it). Returns how many it removed.
bool webSearchSpawn(const Directive& d) {
  return d.skill && (!strcmp(d.skill, "web_search") || !strcmp(d.skill, "web_search_premium"));
}
size_t dropStudioConnectors(JsonDocument& doc, const std::string& keepId) {
  JsonArray tools = doc["tools"].as<JsonArray>();
  size_t dropped = 0;
  for (size_t i = tools.size(); i-- > 0;) {
    if (strcmp(tools[i]["type"] | "", "connector") != 0) continue;
    if (!keepId.empty() && keepId == (const char*)(tools[i]["connector_id"] | "")) continue;
    tools.remove(i);
    dropped++;
  }
  return dropped;
}

// The provider's own run counts for one sub (copied into the ResultEnvelope).
struct RunCounts {
  uint16_t connector = 0;   // runs of the asked connector (CUM-536)
  uint16_t tools = 0;       // every tool.execution entry
  uint16_t web = 0;         // ...that was a web search or fetch
  nimbus::orch::ToolTally byName;   // the same entries by name, plus what was offered
};
// weather_search: Mistral's web_search built-in answers a weather question through it
// (usage "connectors":{"web_search_mcp":1}, probed 27 Oct; it returns no source urls).

// A connector's name in the tally: the device's name for it, else its type, else
// its wire id.
std::string connectorLabel(const nimbus::orch::AttachedConnector& a) {
  if (!a.name.empty()) return a.name;
  return a.type.empty() ? a.id : a.type;
}

// A Mistral web built-in answers through an execution of its own name (a weather
// question runs weather_search, a news one news_search; HFC's probe, 27 Oct): the
// execution IS the built-in running. Offering the built-in idle next to its own run
// printed "weather_search x1, web_search x0" and the head then answered that web
// search never ran (the review).
bool mistralWebExecution(const std::string& n) {
  return n == "web_search" || n == "web_search_premium" || n == "news_search" ||
         n == "weather_search" || n == "web_fetch";
}

// What the request offered and the run never used counts 0 (CUM-824): a built-in
// whose name never ran, and a connector no run counted for (an unrecognized run
// name counts for every connector, so a connector is shown idle only when it surely was).
void tallyOffered(const Provenance& p, const std::vector<std::string>& ranNames, RunCounts& runs) {
  bool webRan = false;
  for (const std::string& n : ranNames) webRan = webRan || mistralWebExecution(n);
  for (const std::string& b : p.builtins) {
    // The web built-in is idle only when no web execution ran under any of its names.
    if (webRan && (b == "web_search" || b == "web_search_premium")) continue;
    runs.byName.offered(b);
  }
  for (const auto& a : p.attached) {
    bool ran = false;
    for (const std::string& n : ranNames)
      ran = ran || (!nimbus::orch::isProviderBuiltinTool(n) &&
                    nimbus::orch::countsAsConnectorRun(n, a.id, p.attached));
    if (!ran) runs.byName.offered(connectorLabel(a));
  }
}
bool isWebTool(const char* name) {
  return strstr(name, "web_search") != nullptr || strstr(name, "web_fetch") != nullptr ||
         strstr(name, "news_search") != nullptr || strstr(name, "weather_search") != nullptr;
}
// Mistral's own web built-ins, by exact name: never a run of an attached connector. A custom
// Studio connector's tool may carry such a name inside its own ("brave_web_search") and is
// that connector's run (check of abe4c6a8).
bool isMistralWebBuiltin(const char* name) {
  for (const char* b : {"web_search", "web_search_premium", "news_search", "weather_search", "web_fetch"})
    if (strcmp(name, b) == 0) return true;
  return false;
}
void bump(uint16_t& n) { if (n < 0xFFFF) n++; }

// The reply text of a Conversations response (the last message.output) and the
// run counts from its tool.execution entries.
std::string outputsReply(const JsonDocument& doc, const Provenance& p, RunCounts& runs) {
  std::string reply;
  runs = RunCounts();
  std::vector<std::string> ranNames;
  for (JsonObjectConst o : doc["outputs"].as<JsonArrayConst>()) {
    const char* type = o["type"] | "";
    if (strcmp(type, "tool.execution") == 0) {
      const char* nm = o["name"] | "";
      runs.byName.ran(nm);
      ranNames.push_back(nm);
      bump(runs.tools);
      // A web tool (web_search, weather_search, news_search, web_fetch) is never a run of
      // an attached connector: "the weather for my calendar events" that ran only
      // weather_search must still read connector NOT called (CUM-536; check of c962b5d0).
      if (isWebTool(nm)) bump(runs.web);
      if (!isMistralWebBuiltin(nm) && nimbus::orch::countsAsConnectorRun(nm, p.askedId, p.attached))
        bump(runs.connector);
      continue;
    }
    if (strcmp(type, "message.output") == 0) reply = mistralSubReplyContent(o);   // string OR chunks, with sources
  }
  tallyOffered(p, ranNames, runs);
  return reply;
}
}  // namespace

// The Conversations request of one sub-agent on `subModel`. `prov` is decided from it.
static std::string subRequestBody(const ProviderDeps& pd, const std::string& subModel, const Directive& d,
                                  Provenance& prov) {
  JsonDocument doc;
  doc["store"]        = true;
  const std::string brief = d.instruction ? d.instruction : "";
  if (helperparts::parted(d)) {   // photos stand in a message entry, before the brief
    JsonObject u = doc["inputs"].to<JsonArray>().add<JsonObject>();
    u["type"] = "message.input";
    u["role"] = "user";
    helperparts::putContent(u, d, brief, helperparts::Wire::Conversations);
  } else {
    wire::putFieldStr(doc["inputs"], brief, "the sub-agent task");
  }
  doc["model"]        = subModel;
  doc["instructions"] = MISTRAL_AGENT_SYS;
  // Studio connectors ride the conversation and run server-side (auto tool_choice
  // - no forcing, so no 422).
  if (pd.attachMistral) pd.attachMistral(doc);
  prov = provenanceOf(pd, doc, d);   // what the task asks for, from the whole attach
  if (webSearchSpawn(d)) {
    const size_t dropped = dropStudioConnectors(doc, prov.askedId);
    if (dropped)
      hlog::logf("mistral sub: web_search spawn - %u Studio connector(s) left off", (unsigned)dropped);
    std::vector<nimbus::orch::AttachedConnector> kept;   // the log and run counts read the wire
    for (const auto& a : prov.attached)
      if (!prov.askedId.empty() && a.id == prov.askedId) kept.push_back(a);
    prov.attached = std::move(kept);
  }
  return serializeBody(doc);
}

// CUM-887: a model that refuses built-in connectors (mistral-large-4-0, code 3004) cannot
// carry a sub-agent's tools. The tools are the point of a sub, so the run moves to this
// model, which takes them (probed live 1 Nov), and the reply names it. A sub with no tools
// to carry stays on the model it was given.
static const char kMistralToolsSubModel[] = "mistral-medium-latest";
static bool attachCarriesTools(const ProviderDeps& pd) {
  if (!pd.attachMistral) return false;
  JsonDocument probe;
  pd.attachMistral(probe);
  return probe["tools"].as<JsonArrayConst>().size() > 0;
}

std::string mistralModelRun(const ProviderDeps& pd, const std::string& model, const Directive& d) {
  const std::string asked = d.model && d.model[0] ? std::string(d.model) : model;
  return misConnectorsRefusedBefore(asked) && attachCarriesTools(pd) ? kMistralToolsSubModel : asked;
}

FabricErr mistralDispatch(const ProviderDeps& pd, const std::string& model,
                          const Directive& d, char outJobId[72]) {
  if (!pd.key || pd.key("mistral").empty()) return FabricErr::Auth;
  const int slot = freeSlot();
  if (slot < 0) return FabricErr::RemoteFail;   // cache full: journal backs off

  // The model the run names (lane DEF: its spend is metered under it).
  const std::string askedModel = (d.model && d.model[0]) ? std::string(d.model) : model;
  std::string subModel = mistralModelRun(pd, model, d);
  Provenance prov;   // CUM-536: decided from the request, applied to the response
  std::string body = subRequestBody(pd, subModel, d, prov);
  BodySplices splices;
  if (!helperparts::splice(body, d, splices)) return FabricErr::BadRequest;
  const size_t requestChars = helperparts::requestChars(body, splices);

  JsonDocument filter;
  filter["conversation_id"] = true;
  JsonObject oi = filter["outputs"].add<JsonObject>();
  // type + content whole: `content` retains BOTH the free-text chunks (the reply)
  // AND the code_interpreter `tool_file` chunks (the file references) - no filter
  // widening beyond this is needed to keep {file_id,file_name,file_type}.
  oi["type"] = true; oi["content"] = true;
  oi["name"] = true;          // tool.execution: which tool ran (connector provenance)
  filter["usage"] = true;     // lane DEF: the run's billed usage (the spend ceiling)
  keepMistralError(filter);   // every error-envelope shape

  JsonDocument doc = makeDoc(pd);   // response -> PSRAM; execJson streams it off the socket
  HeaderList quota;                 // a 429's x-ratelimit-*: which window refused
  const uint32_t t0 = pd.nowMs ? pd.nowMs() : 0;
  int code = mistralRequest(pd, "POST", "/v1/conversations", std::move(body), doc, filter,
                            kSyncSubCeilingMs, &quota, &splices);
  // A Mistral sub runs INSIDE this blocking POST, so a slow sub outlasts the read
  // deadline (the 120 s sync-sub ceiling) and a peer that cuts it after the request
  // went out may have run it: either is "may have started", never the misleading
  // "couldn't start".
  if (code <= 0) return wire::subTransportErr(pd, t0, kSyncSubCeilingMs);
  if (subModel != kMistralToolsSubModel && misRefusedConnectors(code, mistralErrText(doc))) {
    misRememberNoConnectors(subModel);
    hlog::logf("mistral sub: %s refused built-in connectors (HTTP %d) - the run moves to %s",
               subModel.c_str(), code, kMistralToolsSubModel);
    subModel = kMistralToolsSubModel;
    if (d.ran) *d.ran = subModel;
    body = subRequestBody(pd, subModel, d, prov);
    if (!helperparts::splice(body, d, splices)) return FabricErr::BadRequest;
    doc = makeDoc(pd);
    code = mistralRequest(pd, "POST", "/v1/conversations", std::move(body), doc, filter,
                          kSyncSubCeilingMs, &quota, &splices);
    if (code <= 0) return wire::subTransportErr(pd, t0, kSyncSubCeilingMs);
  }
  if (code == 401) return FabricErr::Auth;
  if (code == 429) {
    // Classified exactly like a head turn's 429 (CUM-465): the headers' window,
    // else whatever the provider's text names. A spent Studio connector day reads
    // the same in the body as a per-minute limit; only the headers tell them apart.
    const std::string err = mistralHttpErr("dispatch", code, quota, mistralErrText(doc));
    hlog::logf("mistral %s", err.c_str());
    return wire::rateLimited(d, rateLimitFromError(err));
  }
  if (code != 200) {
    hlog::logf("mistral dispatch HTTP %d: %s", code, mistralErrText(doc).c_str());
    return wire::subHttpErr(code);
  }
  RunCounts runs;
  std::string reply = outputsReply(doc, prov, runs);
  // Lane DEF: the run billed whatever it returned, so it is metered before any check.
  nimbus::orch::meterSubAnswer("mistral", subModel.c_str(),
                               doc["usage"].as<ArduinoJson::JsonVariantConst>(), requestChars,
                               reply.size(), runs.web);
  // Capture any code_interpreter-produced files (poll -> env.artifacts[]).
  std::vector<MistralFileRef> files;
  const int droppedFiles = mistralParseFileRefs(doc, files);
  // A run may produce only a file with no prose; that is still a success. A run with
  // neither finished and billed: unreadable, not refused, so no second copy starts.
  if (reply.empty() && files.empty()) return FabricErr::ParseFail;
  if (subModel != askedModel)
    reply += "\n[note: this ran on " + subModel + " because " + askedModel +
             " cannot use Mistral's built-in tools]";
  if (droppedFiles > 0)
    reply += "\n[note: the run produced " + std::to_string(droppedFiles) +
             " more file(s) beyond the " + std::to_string(nimbus::orch::kMaxArtifacts) +
             "-file capture limit - they were NOT captured]";

  // Cache the finished result under a fresh local id; poll() serves it as Done.
  snprintf(s_cache[slot].id, sizeof(s_cache[slot].id), "m%lx",
           (unsigned long)(pd.nowMs ? pd.nowMs() : 0));
  s_cache[slot].reply = std::move(reply);
  s_cache[slot].files = std::move(files);
  s_cache[slot].used  = false;
  s_cache[slot].connectorCalls = runs.connector;
  s_cache[slot].connectorAsked = prov.asked;
  s_cache[slot].toolRuns = runs.tools;
  s_cache[slot].webRuns = runs.web;
  s_cache[slot].toolNames = runs.byName.render(sizeof(ResultEnvelope::toolNames) - 1);
  if (!prov.attached.empty())
    hlog::logf("mistral sub: connectors attached=%u calls=%u asked=%s",
               (unsigned)prov.attached.size(), (unsigned)runs.connector,
               prov.asked.empty() ? "-" : prov.asked.c_str());
  snprintf(outJobId, 72, "mistral:%s", s_cache[slot].id);
  return FabricErr::Ok;
}

// web.search on Mistral's built-in search: one Conversations request, whatever the head is
// (mistral-large-4-0 refuses the tool). Medium answered the current release 3 of 6 live and
// Small 0 of 6 (evidence/probes/search-model-compare.txt), so the digest also carries the
// sources' own words for the head to read, not only the model's summary of them.
static const char kMistralSearchModel[] = "mistral-medium-latest";
static constexpr size_t kSearchSourceWords = 320;   // bytes of one source's snippets
static constexpr size_t kSearchSources = 5;

// The sources of one web_search execution: info.result is a JSON string, an object of
// {"url","title","snippets":[...]} rows.
static void appendSearchSources(const ProviderDeps& pd, const char* result, std::string& out) {
  JsonDocument d = makeDoc(pd);
  if (!result || deserializeJson(d, result)) return;
  size_t n = 0;
  for (JsonPairConst row : d.as<JsonObjectConst>()) {
    if (n++ >= kSearchSources) break;
    JsonObjectConst r = row.value().as<JsonObjectConst>();
    out += std::string("- ") + (const char*)(r["title"] | "(untitled)") + " | " + (const char*)(r["url"] | "") + "\n";
    std::string words;
    for (JsonVariantConst s : r["snippets"].as<JsonArrayConst>()) {
      words += (const char*)(s | "");
      words += " ";
      if (words.size() > kSearchSourceWords) break;
    }
    if (words.empty()) continue;
    const int keep = nimbus::utf8CapLen(words.data(), (int)words.size(), (int)kSearchSourceWords);
    out += "  " + words.substr(0, (size_t)keep) + "\n";
  }
}

static const char kSearchInstructions[] =
    "You are a web research tool. Search the web and answer the query with the facts you "
    "found. Name the source of each fact. Give dates where they matter. Under 150 words.";
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
const char* searchInstructions() { return kSearchInstructions; }   // lane E2-ABL1: OpenAI's and Anthropic's search
#endif
websearch::Result mistralWebSearch(const ProviderDeps& pd, const std::string& query) {
  websearch::Result res;
  res.hosted = true;
  JsonDocument req;
  req["store"] = false;
  req["model"] = kMistralSearchModel;
  req["instructions"] = kSearchInstructions;
  wire::putFieldStr(req["inputs"], query, "the search query");
  req["tools"].to<JsonArray>().add<JsonObject>()["type"] = "web_search";
  std::string body = serializeBody(req);
  const size_t requestChars = body.size();
  JsonDocument filter;
  JsonObject oi = filter["outputs"].add<JsonObject>();
  oi["type"] = true;
  oi["content"] = true;   // type, text and the tool_reference urls
  oi["info"]["result"] = true;
  filter["usage"] = true;
  keepMistralError(filter);
  JsonDocument doc = makeDoc(pd);
  HeaderList quota;
  const uint32_t t0 = pd.nowMs ? pd.nowMs() : 0;
  const int code = mistralRequest(pd, "POST", "/v1/conversations", std::move(body), doc, filter,
                                  kSyncSubCeilingMs, &quota);
  if (code <= 0) {
    res.err = wire::headTransportError(pd, t0, kSyncSubCeilingMs);
    res.billed = wire::lastExchange().noResponse;
    res.noAnswer = !wire::lastExchange().spendFrozen;   // the spend stop answers here too
    return res;
  }
  if (code != 200) {
    res.err = mistralHttpErr("search", code, quota, mistralErrText(doc));
    return res;
  }
  res.billed = true;
  std::string reply, sources;
  for (JsonObjectConst o : doc["outputs"].as<JsonArrayConst>()) {
    const char* type = o["type"] | "";
    if (strcmp(type, "message.output") == 0) reply = mistralSubReplyContent(o);
    if (strcmp(type, "tool.execution") == 0) appendSearchSources(pd, o["info"]["result"] | "", sources);
  }
  const uint32_t runs = doc["usage"]["connectors"]["web_search"] | 1u;
  nimbus::orch::meterSubAnswer("mistral", kMistralSearchModel, doc["usage"].as<ArduinoJson::JsonVariantConst>(),
                               requestChars, reply.size(), runs);
  if (reply.empty()) {
    res.err = "the search came back with no text";
    res.noAnswer = true;
    return res;
  }
  res.ok = true;
  res.digest = "Answer: " + reply;
  if (!sources.empty()) res.digest += "\nSources, in their own words:\n" + sources;
  return res;
}

FabricErr mistralPoll(const ProviderDeps& pd, const char* jobId, ResultEnvelope& env) {
  (void)pd;
  const char* colon = strchr(jobId, ':');
  if (!colon) return FabricErr::BadRequest;
  const int slot = findSlot(colon + 1);
  if (slot < 0) return FabricErr::NotFound;   // reboot lost the cache: expired

  env.state = JobState::Done;
  // The cached reply may carry a trailing "[note: ... NOT captured]": the one
  // channel reporting uncaptured files must survive a full buffer, so the reply
  // text gives way before it (cut UTF-8-safe, with the visible 16 KB marker).
  {
    const std::string& r = s_cache[slot].reply;
    const size_t noteAt = r.rfind("\n[note:");
    const bool hasNote = noteAt != std::string::npos && r.size() - noteAt < sizeof(env.reply) / 2;
    wire::ReplyWriter w(env.reply, sizeof(env.reply));
    w.append(r.data(), hasNote ? noteAt : r.size());
    if (hasNote) w.appendTail(r.substr(noteAt));
  }
  // v4.1: hand any captured file references to the JobEngine as artifacts[]. It
  // fetches each (stream to SD + FileStore register) on tg_poll, one TLS at a
  // time - the bytes never touch env.reply. type="file", url=file_id (the
  // /v1/files/<id>/content download key), label=file_name (carries the ext).
  int nf = 0;
  for (const auto& f : s_cache[slot].files) {
    if (nf >= nimbus::orch::kMaxArtifacts) break;
    nimbus::orch::Artifact& a = env.artifacts[nf];
    snprintf(a.type, sizeof(a.type), "file");
    snprintf(a.url, sizeof(a.url), "%s", f.id.c_str());
    snprintf(a.label, sizeof(a.label), "%s", f.name.c_str());
    nf++;
  }
  env.artifactCount = nf;
  env.connectorCalls = s_cache[slot].connectorCalls;
  env.toolRuns = s_cache[slot].toolRuns;
  env.webRuns = s_cache[slot].webRuns;
  snprintf(env.toolNames, sizeof(env.toolNames), "%s", s_cache[slot].toolNames.c_str());
  snprintf(env.connectorAsked, sizeof(env.connectorAsked), "%s",
           s_cache[slot].connectorAsked.c_str());
  clearSlot(s_cache[slot]);                   // slot freed after delivery
  return FabricErr::Ok;
}

FabricErr mistralCancel(const ProviderDeps& pd, const char* jobId) {
  (void)pd;
  const char* colon = strchr(jobId, ':');
  if (colon) {
    const int slot = findSlot(colon + 1);
    if (slot >= 0) clearSlot(s_cache[slot]);
  }
  return FabricErr::Ok;                       // idempotent, cache-local
}

}  // namespace providers
}  // namespace agent

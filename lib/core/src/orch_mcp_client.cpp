#include "nimbus/orch/mcp_client.h"

#include "nimbus/json_strict.h"
#include "nimbus/util/b64url.h"   // toolListSum
#include "nimbus/util/sha256.h"

#include <cctype>

namespace nimbus {
namespace orch {
namespace mcp {

using ArduinoJson::DeserializationError;
using ArduinoJson::JsonArrayConst;
using ArduinoJson::JsonDocument;
using ArduinoJson::JsonObject;
using ArduinoJson::JsonObjectConst;
using ArduinoJson::JsonVariantConst;

const char* kProtocolVersion = "2025-06-18";

// ---- request builders --------------------------------------------------------

namespace {
std::string serializeDoc(const JsonDocument& d) {
  std::string out;
  nimbus::serializeStrictJson(d, out);   // a tool's arguments can hold any byte
  return out;
}
}  // namespace

std::string buildInitialize(const std::string& clientName,
                            const std::string& clientVersion) {
  JsonDocument d;
  d["jsonrpc"] = "2.0";
  d["id"] = (int)kIdInitialize;
  d["method"] = "initialize";
  JsonObject p = d["params"].to<JsonObject>();
  p["protocolVersion"] = kProtocolVersion;
  // We advertise no client capabilities we cannot honor (no sampling, no roots).
  p["capabilities"].to<JsonObject>();
  JsonObject ci = p["clientInfo"].to<JsonObject>();
  ci["name"] = clientName.empty() ? "nimbus" : clientName;
  ci["version"] = clientVersion.empty() ? "0" : clientVersion;
  return serializeDoc(d);
}

std::string buildInitializedNotification() {
  JsonDocument d;
  d["jsonrpc"] = "2.0";
  d["method"] = "notifications/initialized";  // no id -> notification
  return serializeDoc(d);
}

std::string buildToolsList(const std::string& cursor) {
  JsonDocument d;
  d["jsonrpc"] = "2.0";
  d["id"] = (int)kIdToolsList;
  d["method"] = "tools/list";
  if (!cursor.empty()) d["params"]["cursor"] = cursor;
  return serializeDoc(d);
}

std::string buildToolsCall(const std::string& toolName, const std::string& argsJson) {
  JsonDocument d;
  d["jsonrpc"] = "2.0";
  d["id"] = (int)kIdToolsCall;
  d["method"] = "tools/call";
  JsonObject p = d["params"].to<JsonObject>();
  p["name"] = toolName;
  // Arguments MUST be an object. A blank or malformed argsJson degrades to {}
  // rather than emitting a request the server will reject.
  JsonDocument ad;
  if (!argsJson.empty() && deserializeJson(ad, argsJson) == DeserializationError::Ok &&
      ad.is<JsonObjectConst>()) {
    p["arguments"] = ad;
  } else {
    p["arguments"].to<JsonObject>();
  }
  return serializeDoc(d);
}

namespace {
// A paginated list request (tools/resources/prompts share this shape).
std::string buildListRequest(int id, const char* method, const std::string& cursor) {
  JsonDocument d;
  d["jsonrpc"] = "2.0";
  d["id"] = id;
  d["method"] = method;
  if (!cursor.empty()) d["params"]["cursor"] = cursor;
  return serializeDoc(d);
}
// A request that carries a single named params object (name+arguments, or uri).
std::string buildNamedCall(int id, const char* method, const char* key,
                           const std::string& value, const std::string* argsJson) {
  JsonDocument d;
  d["jsonrpc"] = "2.0";
  d["id"] = id;
  d["method"] = method;
  JsonObject p = d["params"].to<JsonObject>();
  p[key] = value;
  if (argsJson) {
    JsonDocument ad;
    if (!argsJson->empty() && deserializeJson(ad, *argsJson) == DeserializationError::Ok &&
        ad.is<JsonObjectConst>()) {
      p["arguments"] = ad;
    } else {
      p["arguments"].to<JsonObject>();
    }
  }
  return serializeDoc(d);
}
}  // namespace

std::string buildResourcesList(const std::string& cursor) {
  return buildListRequest(kIdResourcesList, "resources/list", cursor);
}
std::string buildResourceTemplatesList(const std::string& cursor) {
  return buildListRequest(kIdResourceTemplates, "resources/templates/list", cursor);
}
std::string buildPromptsList(const std::string& cursor) {
  return buildListRequest(kIdPromptsList, "prompts/list", cursor);
}
std::string buildResourcesRead(const std::string& uri) {
  return buildNamedCall(kIdResourcesRead, "resources/read", "uri", uri, nullptr);
}
std::string buildPromptsGet(const std::string& promptName, const std::string& argsJson) {
  return buildNamedCall(kIdPromptsGet, "prompts/get", "name", promptName, &argsJson);
}

// ---- error copy --------------------------------------------------------------

namespace {
struct Words {
  const char* before;   // the server's name
  const char* after;    // ... and the detail
  const char* next;     // the one next step
};
Words wordsOf(ErrorKind kind) {
  switch (kind) {
    case ErrorKind::Timeout:
      return {"", " did not respond in time", ". Check that the server URL is reachable and the server is up, then try again."};
    case ErrorKind::Connect:
      return {"Could not connect to ", "", ". Check the server URL and the network, then try again."};
    case ErrorKind::Unauthorized:
      return {"", " rejected the credential", ". Update this connector's token on the device web page, then try again."};
    case ErrorKind::Http:
      return {"", " returned an HTTP error", ". Check the server URL is the MCP endpoint, then try again."};
    case ErrorKind::Malformed:
      return {"", " sent a response that could not be read", ". Confirm the URL points at a Streamable HTTP MCP endpoint, then try again."};
    case ErrorKind::Rpc:
      return {"", " reported an error", "."};
    case ErrorKind::TooLarge:
      return {"", " sent more data than the device can hold", ". Ask the server for fewer items, or narrow the request."};
    case ErrorKind::Empty:
      return {"", " returned no result", ". Try again; if it persists, check the server."};
    default:
      return {"", "", ""};
  }
}
std::string errorLine(ErrorKind kind, const std::string& serverName, const std::string& detail, const char* next) {
  if (kind == ErrorKind::None) return "";
  const Words w = wordsOf(kind);
  std::string out = w.before;
  out += serverName.empty() ? "the MCP server" : "MCP server ";
  out += serverName;
  out += w.after;
  if (!detail.empty()) {
    out += " (";
    out += detail;
    out += ")";
  }
  return out += next ? next : w.next;
}
}  // namespace

std::string nextStepError(ErrorKind kind, const std::string& serverName,
                          const std::string& detail) {
  return errorLine(kind, serverName, detail, nullptr);
}

bool isTransportError(ErrorKind k) {
  // The three kinds exchange() sets from the socket read itself (no usable HTTP
  // response, or a body truncated at the size cap). The rest are parser verdicts
  // on a real body. See the header for why the seam must prefer these.
  return k == ErrorKind::Timeout || k == ErrorKind::Connect || k == ErrorKind::TooLarge;
}

// ---- Streamable HTTP body extraction -----------------------------------------

namespace {

bool containsCI(const std::string& hay, const char* needle) {
  std::string h = hay, n = needle;
  for (char& c : h) c = (char)std::tolower((unsigned char)c);
  for (char& c : n) c = (char)std::tolower((unsigned char)c);
  return h.find(n) != std::string::npos;
}

// True if `doc` looks like the JSON-RPC RESPONSE we asked for: an object that
// carries "result" or "error". (Server-to-client requests/notifications on the
// SSE stream carry "method" instead and are ignored.)
bool isRpcResponse(const JsonDocument& doc) {
  if (!doc.is<JsonObjectConst>()) return false;
  return !doc["result"].isNull() || !doc["error"].isNull();
}

// Pull the JSON-RPC response object out of an SSE (text/event-stream) body. The
// stream is a sequence of events; each event's payload is one or more `data:`
// lines concatenated with '\n'. We scan every event, parse its data as JSON, and
// keep the LAST one that is a JSON-RPC response (a stream may carry unrelated
// server notifications before the answer). Returns true and fills `out` on hit.
bool extractFromSse(const std::string& body, JsonDocument& out) {
  std::string data;          // accumulated data for the current event
  bool found = false;
  size_t i = 0;
  const size_t n = body.size();
  auto flush = [&]() {
    if (!data.empty()) {
      JsonDocument tmp;
      if (deserializeJson(tmp, data) == DeserializationError::Ok && isRpcResponse(tmp)) {
        out = tmp;
        found = true;
      }
      data.clear();
    }
  };
  while (i <= n) {
    // Read one line (up to '\n'); treat end-of-string as a final line.
    size_t nl = body.find('\n', i);
    std::string line = (nl == std::string::npos) ? body.substr(i) : body.substr(i, nl - i);
    if (!line.empty() && line.back() == '\r') line.pop_back();  // CRLF tolerant
    if (line.empty()) {
      flush();  // blank line ends the current event
    } else if (line.rfind("data:", 0) == 0) {
      std::string payload = line.substr(5);
      if (!payload.empty() && payload.front() == ' ') payload.erase(0, 1);  // strip one lead space
      if (!data.empty()) data += "\n";
      data += payload;
    }
    // other fields (event:, id:, retry:, comments) are ignored
    if (nl == std::string::npos) break;
    i = nl + 1;
  }
  flush();  // a stream that does not end in a blank line
  return found;
}

// Common front end for every parser: validate the HTTP status, select the body
// shape (JSON vs SSE), deserialize, and split into "got a result object" vs an
// ErrorKind. On success `out` holds the JSON-RPC "result" object.
ErrorKind extractResult(int httpStatus, const std::string& contentType,
                        const std::string& body, JsonDocument& out,
                        std::string& rpcDetail) {
  if (httpStatus == 401 || httpStatus == 403) return ErrorKind::Unauthorized;
  if (httpStatus < 200 || httpStatus >= 300) {
    rpcDetail = "HTTP " + std::to_string(httpStatus);
    return ErrorKind::Http;
  }
  if (body.empty()) return ErrorKind::Empty;
  // Parse both shapes, ordered by the content-type hint but never trusting it
  // blindly: a server that mislabels (or omits) Content-Type must still parse.
  JsonDocument env;  // the JSON-RPC envelope
  auto tryJson = [&](JsonDocument& out) {
    return deserializeJson(out, body) == DeserializationError::Ok && isRpcResponse(out);
  };
  bool haveEnv = false;
  if (containsCI(contentType, "text/event-stream")) {
    haveEnv = extractFromSse(body, env) || tryJson(env);
  } else {
    haveEnv = tryJson(env) || extractFromSse(body, env);
  }
  if (!haveEnv) return ErrorKind::Malformed;
  if (!env["error"].isNull()) {
    JsonObjectConst e = env["error"].as<JsonObjectConst>();
    const char* msg = e["message"] | "";
    long code = e["code"] | 0;
    rpcDetail = msg[0] ? std::string(msg) : ("code " + std::to_string(code));
    return ErrorKind::Rpc;
  }
  out = env["result"];
  return ErrorKind::None;
}

}  // namespace

// ---- typed parsers -----------------------------------------------------------

InitializeResult parseInitialize(int httpStatus, const std::string& contentType,
                                 const std::string& body, const std::string& serverName) {
  InitializeResult r;
  JsonDocument result;
  std::string detail;
  ErrorKind k = extractResult(httpStatus, contentType, body, result, detail);
  if (k != ErrorKind::None) {
    r.error = k;
    r.errorMsg = nextStepError(k, serverName, detail);
    return r;
  }
  r.ok = true;
  r.protocolVersion = (const char*)(result["protocolVersion"] | "");
  JsonObjectConst si = result["serverInfo"].as<JsonObjectConst>();
  r.serverName = (const char*)(si["name"] | "");
  r.serverVersion = (const char*)(si["version"] | "");
  JsonVariantConst caps = result["capabilities"];
  r.hasTools = !caps["tools"].isNull();
  r.hasResources = !caps["resources"].isNull();
  r.hasPrompts = !caps["prompts"].isNull();
  r.resourcesSubscribe = (caps["resources"]["subscribe"] | false);
  r.toolsListChanged = (caps["tools"]["listChanged"] | false);
  r.resourcesListChanged = (caps["resources"]["listChanged"] | false);
  r.promptsListChanged = (caps["prompts"]["listChanged"] | false);
  return r;
}

ToolsListResult parseToolsList(int httpStatus, const std::string& contentType,
                               const std::string& body, const std::string& serverName) {
  ToolsListResult r;
  JsonDocument result;
  std::string detail;
  ErrorKind k = extractResult(httpStatus, contentType, body, result, detail);
  if (k != ErrorKind::None) {
    r.error = k;
    r.errorMsg = nextStepError(k, serverName, detail);
    return r;
  }
  r.ok = true;
  r.nextCursor = (const char*)(result["nextCursor"] | "");
  for (JsonObjectConst t : result["tools"].as<JsonArrayConst>()) {
    ToolDef td;
    td.name = (const char*)(t["name"] | "");
    if (td.name.empty()) continue;  // a nameless tool is not callable; skip it
    td.description = (const char*)(t["description"] | "");
    JsonVariantConst schema = t["inputSchema"];
    if (schema.is<JsonObjectConst>()) {
      serializeJson(schema, td.inputSchemaJson);
    } else {
      td.inputSchemaJson = "{}";
    }
    const JsonVariantConst reads = t["annotations"]["readOnlyHint"];
    if (reads.is<bool>()) td.mark = reads.as<bool>() ? ToolMark::Reads : ToolMark::Changes;
    r.tools.push_back(std::move(td));
  }
  return r;
}

std::string toolListSum(const std::vector<ToolDef>& tools) {
  nimbus::crypto::Sha256 h;
  const auto after = [](const ToolDef& a, const ToolDef& b) {   // by name, and two of one name as they stand
    const int c = a.name.compare(b.name);
    return c > 0 || (c == 0 && &a > &b);
  };
  const ToolDef* last = nullptr;
  for (size_t i = 0; i < tools.size(); ++i) {   // 48 at most: no sorted copy
    const ToolDef* next = nullptr;
    for (const ToolDef& t : tools)
      if ((!last || after(t, *last)) && (!next || after(*next, t))) next = &t;
    const uint32_t head[] = {(uint32_t)next->mark, (uint32_t)next->name.size(), (uint32_t)next->description.size(),
                             (uint32_t)next->inputSchemaJson.size()};   // where one field ends, the next begins
    h.update(reinterpret_cast<const uint8_t*>(head), sizeof(head));
    for (const std::string* field : {&next->name, &next->description, &next->inputSchemaJson}) h.update(*field);
    last = next;
  }
  uint8_t d[nimbus::crypto::Sha256::kDigestLen];
  h.final(d);
  return nimbus::b64::urlEncode(d, 16);
}

size_t appendToolsWithinBudget(std::vector<ToolDef>& acc,
                               const std::vector<ToolDef>& page, size_t budget) {
  size_t dropped = 0;
  for (const ToolDef& t : page) {
    if (acc.size() >= budget) {
      dropped++;          // budget reached: drop the rest of the page, in order
      continue;
    }
    acc.push_back(t);
  }
  return dropped;
}

CallToolResult parseCallTool(int httpStatus, const std::string& contentType,
                             const std::string& body, const std::string& serverName) {
  CallToolResult r;
  JsonDocument result;
  std::string detail;
  ErrorKind k = extractResult(httpStatus, contentType, body, result, detail);
  if (k != ErrorKind::None) {
    r.error = k;
    r.errorMsg = nextStepError(k, serverName, detail);
    return r;
  }
  r.ok = true;
  r.isError = (result["isError"] | false);
  // Flatten the content[] array into text. MCP content blocks are typed; we
  // surface text blocks and name the others so a non-text result is not silent.
  std::string text;
  for (JsonObjectConst block : result["content"].as<JsonArrayConst>()) {
    const char* type = block["type"] | "";
    if (std::string(type) == "text") {
      if (!text.empty()) text += "\n";
      text += (const char*)(block["text"] | "");
    } else if (type[0]) {
      if (!text.empty()) text += "\n";
      text += "[" + std::string(type) + " content]";
    }
  }
  // Some servers return a structuredContent object and no text block; carry it
  // so the model still gets the payload rather than an empty result.
  if (text.empty() && !result["structuredContent"].isNull()) {
    serializeJson(result["structuredContent"], text);
  }
  r.text = text;
  return r;
}

CallToolResult callOutcome(bool sent, ErrorKind transport, int httpStatus, const std::string& contentType,
                           const std::string& body, const std::string& serverName) {
  CallToolResult r = parseCallTool(httpStatus, contentType, body, serverName);
  if (r.ok || r.error == ErrorKind::Rpc) return r;
  const bool refused = httpStatus >= 300 && httpStatus < 500;
  r.unsure = sent && !refused;
  if (refused) return r;
  if (transport != ErrorKind::None) r.error = transport;
  r.errorMsg = errorLine(r.error, serverName, r.error == ErrorKind::Http ? "HTTP " + std::to_string(httpStatus) : std::string(),
                         r.unsure ? ". The call was sent and may have gone through, so the same call again could do it twice." : nullptr);
  return r;
}

bool holdsAnswer(const std::string& contentType, const std::string& body) {
  JsonDocument result;
  std::string detail;
  const ErrorKind k = extractResult(200, contentType, body, result, detail);
  return k == ErrorKind::None || k == ErrorKind::Rpc;
}

// ---- resources / prompts parsers ---------------------------------------------

namespace {
// Shared front-end: run extractResult and, on failure, stamp error+errorMsg on
// any result struct that has those three fields. Returns true when a result
// object was obtained (out is filled), false when the caller should return early.
template <class R>
bool beginParse(int httpStatus, const std::string& contentType, const std::string& body,
                const std::string& serverName, JsonDocument& out, R& r) {
  std::string detail;
  ErrorKind k = extractResult(httpStatus, contentType, body, out, detail);
  if (k != ErrorKind::None) {
    r.error = k;
    r.errorMsg = nextStepError(k, serverName, detail);
    return false;
  }
  r.ok = true;
  return true;
}
}  // namespace

ResourcesListResult parseResourcesList(int httpStatus, const std::string& contentType,
                                       const std::string& body, const std::string& serverName) {
  ResourcesListResult r;
  JsonDocument result;
  if (!beginParse(httpStatus, contentType, body, serverName, result, r)) return r;
  r.nextCursor = (const char*)(result["nextCursor"] | "");
  for (JsonObjectConst e : result["resources"].as<JsonArrayConst>()) {
    ResourceDef d;
    d.uri = (const char*)(e["uri"] | "");
    if (d.uri.empty()) continue;  // a resource with no URI is not readable; skip it
    d.name = (const char*)(e["name"] | "");
    d.description = (const char*)(e["description"] | "");
    d.mimeType = (const char*)(e["mimeType"] | "");
    r.resources.push_back(std::move(d));
  }
  return r;
}

ResourceTemplatesListResult parseResourceTemplatesList(int httpStatus, const std::string& contentType,
                                                       const std::string& body,
                                                       const std::string& serverName) {
  ResourceTemplatesListResult r;
  JsonDocument result;
  if (!beginParse(httpStatus, contentType, body, serverName, result, r)) return r;
  r.nextCursor = (const char*)(result["nextCursor"] | "");
  for (JsonObjectConst e : result["resourceTemplates"].as<JsonArrayConst>()) {
    ResourceTemplateDef d;
    d.uriTemplate = (const char*)(e["uriTemplate"] | "");
    if (d.uriTemplate.empty()) continue;  // no template is not usable; skip it
    d.name = (const char*)(e["name"] | "");
    d.description = (const char*)(e["description"] | "");
    d.mimeType = (const char*)(e["mimeType"] | "");
    r.templates.push_back(std::move(d));
  }
  return r;
}

ResourceReadResult parseResourcesRead(int httpStatus, const std::string& contentType,
                                      const std::string& body, const std::string& serverName) {
  ResourceReadResult r;
  JsonDocument result;
  if (!beginParse(httpStatus, contentType, body, serverName, result, r)) return r;
  std::string text;
  for (JsonObjectConst c : result["contents"].as<JsonArrayConst>()) {
    JsonVariantConst t = c["text"];
    if (t.is<const char*>() && t.as<const char*>()) {
      if (!text.empty()) text += "\n";
      text += t.as<const char*>();
    } else if (!c["blob"].isNull()) {
      const char* mime = c["mimeType"] | "binary";
      if (!text.empty()) text += "\n";
      text += "[binary " + std::string(mime) + "]";
    }
  }
  r.text = text;
  return r;
}

PromptsListResult parsePromptsList(int httpStatus, const std::string& contentType,
                                   const std::string& body, const std::string& serverName) {
  PromptsListResult r;
  JsonDocument result;
  if (!beginParse(httpStatus, contentType, body, serverName, result, r)) return r;
  r.nextCursor = (const char*)(result["nextCursor"] | "");
  for (JsonObjectConst e : result["prompts"].as<JsonArrayConst>()) {
    PromptDef d;
    d.name = (const char*)(e["name"] | "");
    if (d.name.empty()) continue;  // a nameless prompt is not gettable; skip it
    d.description = (const char*)(e["description"] | "");
    for (JsonObjectConst a : e["arguments"].as<JsonArrayConst>()) {
      PromptArg pa;
      pa.name = (const char*)(a["name"] | "");
      if (pa.name.empty()) continue;
      pa.description = (const char*)(a["description"] | "");
      pa.required = (a["required"] | false);
      d.arguments.push_back(std::move(pa));
    }
    r.prompts.push_back(std::move(d));
  }
  return r;
}

PromptGetResult parsePromptsGet(int httpStatus, const std::string& contentType,
                                const std::string& body, const std::string& serverName) {
  PromptGetResult r;
  JsonDocument result;
  if (!beginParse(httpStatus, contentType, body, serverName, result, r)) return r;
  r.description = (const char*)(result["description"] | "");
  std::string text;
  for (JsonObjectConst m : result["messages"].as<JsonArrayConst>()) {
    const char* role = m["role"] | "";
    JsonVariantConst content = m["content"];
    std::string line;
    // content may be a single typed block {type,text} or an array of them.
    auto appendBlock = [&](JsonObjectConst block) {
      const char* type = block["type"] | "";
      if (std::string(type) == "text") {
        if (!line.empty()) line += " ";
        line += (const char*)(block["text"] | "");
      } else if (type[0]) {
        if (!line.empty()) line += " ";
        line += "[" + std::string(type) + " content]";
      }
    };
    if (content.is<JsonArrayConst>()) {
      for (JsonObjectConst block : content.as<JsonArrayConst>()) appendBlock(block);
    } else if (content.is<JsonObjectConst>()) {
      appendBlock(content.as<JsonObjectConst>());
    }
    if (!text.empty()) text += "\n";
    text += (role[0] ? std::string(role) + ": " : "") + line;
  }
  r.text = text;
  return r;
}

// ---- server notifications ----------------------------------------------------

namespace {
NotifyKind classifyMethod(const std::string& m) {
  if (m == "notifications/tools/list_changed") return NotifyKind::ToolsListChanged;
  if (m == "notifications/resources/list_changed") return NotifyKind::ResourcesListChanged;
  if (m == "notifications/prompts/list_changed") return NotifyKind::PromptsListChanged;
  if (m == "notifications/resources/updated") return NotifyKind::ResourceUpdated;
  if (m == "notifications/progress") return NotifyKind::Progress;
  if (m == "notifications/message") return NotifyKind::Message;
  if (m == "notifications/cancelled") return NotifyKind::Cancelled;
  return NotifyKind::Other;
}

// A JSON-RPC notification is an object with "method" and NO "id".
bool isNotification(const JsonDocument& doc) {
  if (!doc.is<JsonObjectConst>()) return false;
  return !doc["method"].isNull() && doc["id"].isNull();
}

void fillNotification(const JsonDocument& doc, ServerNotification& out) {
  out.method = (const char*)(doc["method"] | "");
  out.kind = classifyMethod(out.method);
  JsonVariantConst p = doc["params"];
  if (out.kind == NotifyKind::Progress) {
    JsonVariantConst tok = p["progressToken"];
    if (tok.is<const char*>() && tok.as<const char*>()) out.progressToken = tok.as<const char*>();
    else if (tok.is<long long>()) out.progressToken = std::to_string(tok.as<long long>());
    out.progress = p["progress"] | 0.0;
    out.total = p["total"] | 0.0;
  } else if (out.kind == NotifyKind::ResourceUpdated) {
    out.uri = (const char*)(p["uri"] | "");
  }
}

// Scan an SSE body for the LAST event object that is a notification.
bool lastNotificationFromSse(const std::string& body, JsonDocument& out) {
  std::string data;
  bool found = false;
  size_t i = 0;
  const size_t n = body.size();
  auto flush = [&]() {
    if (!data.empty()) {
      JsonDocument tmp;
      if (deserializeJson(tmp, data) == DeserializationError::Ok && isNotification(tmp)) {
        out = tmp;
        found = true;
      }
      data.clear();
    }
  };
  while (i <= n) {
    size_t nl = body.find('\n', i);
    std::string line = (nl == std::string::npos) ? body.substr(i) : body.substr(i, nl - i);
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty()) {
      flush();
    } else if (line.rfind("data:", 0) == 0) {
      std::string payload = line.substr(5);
      if (!payload.empty() && payload.front() == ' ') payload.erase(0, 1);
      if (!data.empty()) data += "\n";
      data += payload;
    }
    if (nl == std::string::npos) break;
    i = nl + 1;
  }
  flush();
  return found;
}
}  // namespace

ServerNotification parseServerNotification(const std::string& contentType,
                                           const std::string& body) {
  ServerNotification out;
  if (body.empty()) return out;
  JsonDocument doc;
  if (containsCI(contentType, "text/event-stream")) {
    if (!lastNotificationFromSse(body, doc)) return out;
  } else {
    if (deserializeJson(doc, body) != DeserializationError::Ok || !isNotification(doc)) {
      // Fall back to an SSE scan in case the content-type was mislabeled.
      if (!lastNotificationFromSse(body, doc)) return out;
    }
  }
  fillNotification(doc, out);
  return out;
}

bool isListChanged(NotifyKind k) {
  return k == NotifyKind::ToolsListChanged || k == NotifyKind::ResourcesListChanged ||
         k == NotifyKind::PromptsListChanged;
}

// ---- namespacing -------------------------------------------------------------

std::string slugifyServer(const std::string& name) {
  std::string out;
  out.reserve(name.size());
  bool lastUnderscore = false;
  for (char c : name) {
    char lc;
    if (c >= 'A' && c <= 'Z') lc = (char)(c - 'A' + 'a');
    else lc = c;
    if ((lc >= 'a' && lc <= 'z') || (lc >= '0' && lc <= '9')) {
      out += lc;
      lastUnderscore = false;
    } else if (!lastUnderscore && !out.empty()) {
      out += '_';
      lastUnderscore = true;
    }
  }
  while (!out.empty() && out.back() == '_') out.pop_back();
  return out.empty() ? std::string("server") : out;
}

std::string namespacedTool(const std::string& serverSlug, const std::string& tool) {
  // The tool segment is slugified too so a server tool named "get-file" or
  // "search/all" cannot smuggle a wire-hostile char into the registry name.
  return "mcp." + serverSlug + "." + slugifyServer(tool);
}

bool isNamespaced(const std::string& registryName) {
  return registryName.rfind("mcp.", 0) == 0;
}

std::string serverOf(const std::string& registryName) {
  if (!isNamespaced(registryName)) return "";
  size_t a = 4;  // after "mcp."
  size_t b = registryName.find('.', a);
  if (b == std::string::npos) return "";
  return registryName.substr(a, b - a);
}

std::string coolingDownError(const std::string& serverName, uint32_t leftS) {
  return "MCP server " + serverName + " is cooling down after repeated failures, for about " + std::to_string(leftS) + " more seconds.";
}

std::string listUnreadError(ErrorKind kind, const std::string& serverName, uint32_t restMs) {
  if (restMs) return coolingDownError(serverName, restMs / 1000);
  return nextStepError(kind, serverName, "its list of tools is not read yet; nothing was sent");
}

bool spelledNamespaced(const std::string& spelled) {
  return spelled.size() > 4 && spelled.compare(0, 3, "mcp") == 0 && (spelled[3] == '.' || spelled[3] == '_');
}

bool namesToolOf(const std::string& slug, const std::string& spelled) {
  const size_t end = 4 + slug.size();   // where the tool's own name begins: behind one more '.' or '_'
  return !slug.empty() && spelledNamespaced(spelled) && spelled.size() > end + 1 && spelled.compare(4, slug.size(), slug) == 0 &&
         spelled[end] == spelled[3];
}

}  // namespace mcp
}  // namespace orch
}  // namespace nimbus

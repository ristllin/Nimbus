#pragma once
// Which key is on the device, and whose it is (lane E2-Z74, the owner's ask of 12 Dec 2026).
//
// The Models page shows the last four characters of each stored key, so the owner can tell
// which key is set, and, where a provider says so on the answers the device already gets,
// the organization and workspace the key belongs to. Rules:
//   * Only the last four characters ever leave the device, only to the signed-in owner
//     (GET /api/orch), and none for a key shorter than twelve characters.
//   * The owner facts are what the provider's documented response headers carry, kept in RAM
//     for this boot (no stored setting), tied to the key they were heard with: a replaced key
//     shows nothing until its own answer arrives. No request is ever made to learn them.
//   * Nothing here is logged, and none of it reaches a prompt.
//
// Documented sources (read 12 Dec 2026):
//   Anthropic: https://platform.claude.com/docs/en/api/overview#response-headers
//     anthropic-organization-id (an id), anthropic-workspace-id (an id, e.g. wrkspc_...).
//   OpenAI: https://developers.openai.com/api/reference/overview#debugging-requests
//     openai-organization ("The organization associated with the request").
//   Mistral, Z.ai and the Cumulo router document no such header: nothing is shown for them.
#include <ArduinoJson.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace nimbus::orch::keyowner {

inline constexpr size_t kTailChars = 4;        // the most of a key the page ever sees
inline constexpr size_t kTailMinKeyLen = 12;   // a shorter key shows no characters at all
inline constexpr size_t kValueMax = 64;        // a longer header value is not kept
inline constexpr size_t kLineMax = 256;        // a longer header line is not read

// The last four characters of `key`, or "" when the key is shorter than twelve characters
// or its tail is not plain printable ASCII.
std::string keyTail(const std::string& key);

// A fingerprint of a key, so an owner fact heard with one key is never shown under another.
// 0 for an empty key. Kept in RAM only, never sent anywhere.
uint64_t keyPrint(const char* key, size_t len);
inline uint64_t keyPrint(const std::string& key) { return keyPrint(key.data(), key.size()); }

// The provider whose documented owner headers an answer from `host` carries
// ("anthropic", "openai"), or nullptr for any other host.
const char* providerForHost(const std::string& host);

enum class Part : uint8_t { None, Org, Workspace };

// One response header line ("Name: value", no line break): the documented owner part of
// `provider` it carries, with its value trimmed into `value`. None for any other header,
// another provider's header, an empty or over-long value, or a value with a control or
// non-ASCII byte (malformed: nothing is kept).
Part parseHeaderLine(const char* provider, const char* line, size_t len, std::string& value);

// The key a provider request carries: the x-api-key header, else the Authorization
// header's Bearer value; its fingerprint (0 when none).
uint64_t requestKeyPrint(const std::vector<std::pair<std::string, std::string>>& headers);

struct Owner {
  std::string org;
  std::string workspace;
  bool empty() const { return org.empty() && workspace.empty(); }
};

// Keep one heard part for `provider`, sent with the key whose fingerprint is `print`. A new
// fingerprint drops what the earlier key's answers said.
void note(const char* provider, uint64_t print, Part part, const std::string& value);
// What this boot heard for `provider` with the key `print`; empty when nothing, or when it
// was heard with another key.
Owner heard(const char* provider, uint64_t print);
// Test seam: forget everything heard.
void forgetAll();

// One header line of an answer from `host` to a request sent with the key `print`: kept
// when it is a documented owner header. Cheap for every other host (one compare).
void noteHeaderLine(const std::string& host, uint64_t print, const char* line, size_t len);
// The same, reading the key off the request's headers (the turn transports).
void noteResponseHeader(const std::string& host,
                        const std::vector<std::pair<std::string, std::string>>& requestHeaders,
                        const char* line, size_t len);

// The page's fields for one stored key (the owner-only GET /api/orch answer): "keyTail" when
// the key shows one, and "keyOrg" / "keyWs" when this boot heard them with this key.
// `provider` may be nullptr (a key no provider tells about: the custom endpoint, web search).
void keyFacts(ArduinoJson::JsonObject o, const char* provider, const std::string& key);

}  // namespace nimbus::orch::keyowner

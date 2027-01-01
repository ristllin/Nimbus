#pragma once
// docs_online - the tool docs.online (lane E2-KNOW1): the newest copy of a documentation page, read from the public
// repository's main branch. The caller names a page of the docs pack (or the changelog), never an address: host,
// repository and path are fixed here. One bounded part per call. The platform supplies the GET.
#include <ArduinoJson.h>

#include <cstddef>
#include <functional>
#include <string>

#include "nimbus/orch/tool_registry.h"

namespace nimbus {
namespace docs {

inline constexpr char kOnlineHost[] = "raw.githubusercontent.com";
inline constexpr char kOnlineRoot[] = "/ristllin/Nimbus/main/";
inline constexpr size_t kOnlinePart = 3500;          // text bytes of one part
inline constexpr size_t kOnlineMaxBytes = 600 * 1024;  // the most a page may be (the changelog grows)
inline constexpr int kOnlineMaxPart = (int)(kOnlineMaxBytes / kOnlinePart);
inline constexpr char kChangelogPath[] = "docs/changelog.md";

// GET https://<kOnlineHost><path>: skips the first `skip` bytes of the page and puts at most `want` of what follows in
// `out`; `more` is true when the page goes on after them. False: `err` says why (an HTTP status, no connection).
using OnlineGet = std::function<bool(const std::string& path, size_t skip, size_t want, std::string& out, bool& more,
                                     std::string& err)>;

// The repository path of a page named as docs.list names it (or "changelog"); empty when unknown.
std::string onlinePath(const std::string& page);

// The tool: args {page, part?}; `version` is the running firmware's.
orch::ToolResult online(ArduinoJson::JsonObjectConst args, const char* version, const OnlineGet& get);

}  // namespace docs
}  // namespace nimbus

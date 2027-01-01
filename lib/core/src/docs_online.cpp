#include "nimbus/docs_online.h"

#include <cstdlib>

#include "nimbus/docs_pack.h"

namespace nimbus {
namespace docs {

namespace {

bool continuation(char c) { return (static_cast<unsigned char>(c) & 0xC0) == 0x80; }

// The part's own text out of a window that starts at its first byte and holds up to 3 bytes of what follows: a code
// point cut by the border belongs to the part it starts in.
std::string partOf(const std::string& window, bool first) {
  size_t a = 0, b = window.size() < kOnlinePart ? window.size() : kOnlinePart;
  while (!first && a < b && continuation(window[a])) a++;
  while (b < window.size() && continuation(window[b])) b++;
  return window.substr(a, b - a);
}

int partNumber(ArduinoJson::JsonVariantConst v) {
  const int n = v.is<const char*>() ? std::atoi(v.as<const char*>()) : (v | 1);
  return n < 1 ? 1 : n;
}

}  // namespace

std::string onlinePath(const std::string& page) {
  if (page == "changelog") return kChangelogPath;
  const DocFile* f = findFile(page);
  return f && f->path ? std::string(f->path) : std::string();
}

orch::ToolResult online(ArduinoJson::JsonObjectConst args, const char* version, const OnlineGet& get) {
  const std::string page = args["page"].is<const char*>() ? args["page"].as<const char*>() : "";
  const std::string path = onlinePath(page);
  if (path.empty())
    return orch::ToolResult::fail("no page '" + page + "': the names are the files of docs_list, and changelog");
  const int part = partNumber(args["part"]);
  if (part > kOnlineMaxPart) return orch::ToolResult::fail("no such part");
  std::string window, err;
  bool more = false;
  if (!get || !get(kOnlineRoot + path, (size_t)(part - 1) * kOnlinePart, kOnlinePart + 3, window, more, err))
    return orch::ToolResult::fail("the online page could not be read: " + (err.empty() ? "no connection" : err));
  const std::string text = partOf(window, part == 1);
  if (text.empty()) return orch::ToolResult::fail("the page has no part " + std::to_string(part));
  const bool next = more || window.size() > kOnlinePart;
  std::string out = "Running version " + std::string(version) +
                    ". This page is from the main branch, which may describe a newer one. " + path + ", part " +
                    std::to_string(part) + (next ? " (more in part " + std::to_string(part + 1) + ")" : " (the last)") +
                    ".\n\n" + text;
  return orch::ToolResult::ok(out);
}

}  // namespace docs
}  // namespace nimbus

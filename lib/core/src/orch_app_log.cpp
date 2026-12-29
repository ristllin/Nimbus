// orch_app_log.cpp - what the device keeps about the tools of connected apps (nimbus/orch/app_log.h).
#include "nimbus/orch/app_log.h"

#include <cstdio>
#include <cstdlib>

namespace nimbus {
namespace orch {

namespace {
constexpr size_t kRow = 128;

// " <server>__<tool> <mark>\n": a row of `says`, and the end of a counted one. Its length.
size_t rowOf(char* row, const char* server, const char* tool, char mark) {
  const size_t n = (size_t)std::snprintf(row, kRow, " %.48s%s%.64s %c\n", server ? server : "", server ? "__" : "", tool, mark);
  for (char* c = row + 1; c < row + n - 3; ++c)
    if (*c <= ' ' || *c > '~' || *c == '@') *c = '_';
  return n;
}

// Every row of `s` that begins with "<sign><server><end>". False: there was none.
bool drop(std::string& s, char sign, const char* server, const char* end) {
  char head[kRow];
  std::snprintf(head, kRow, "%c%.48s%s", sign, server, end);
  bool any = false;
  for (size_t at; (at = s.find(head)) != std::string::npos; any = true) s.erase(at, s.find('\n', at) + 1 - at);
  return any;
}
}  // namespace

void AppLog::wholeLines() { text.erase(text.rfind('\n') + 1); }

bool AppLog::listRead(const char* server, const std::vector<mcp::ToolDef>& tools, const std::string& sum) {
  char row[kRow];
  drop(says, ' ', server, "__");
  const auto say = [&](const char* tool, char mark) {
    rowOf(row, server, tool, mark);
    says += row;
  };
  for (const mcp::ToolDef& t : tools) say(t.name.c_str(), "nrc"[(int)t.mark]);
  if (tools.empty()) say("", 'n');
  std::snprintf(row, kRow, "@%.48s ", server);
  const size_t at = text.find(row);
  if (at != std::string::npos) return text.compare(text.find(' ', at) + 1, sum.size(), sum) != 0;
  text += row;
  text += sum;
  text += '\n';
  owed = true;
  return false;
}

void AppLog::approvals(const std::vector<ConnectorInfo>& before, const std::vector<ConnectorInfo>& after) {
  const std::vector<ConnectorInfo>* const lists[] = {&before, &after};
  for (int i = 0; i < 2; ++i)
    for (const ConnectorInfo& c : *lists[i]) {
      if (!c.deviceDialed || !c.approved) continue;
      bool same = false;   // the same approval stands in the other list
      for (const ConnectorInfo& o : *lists[!i]) same |= o.deviceDialed && o.approved && o.name == c.name && o.url == c.url;
      if (!same) forget(mcp::slugifyServer(c.name).c_str());
    }
}

bool AppLog::known(const char* server) const {
  char row[kRow];
  std::snprintf(row, kRow, "@%.48s ", server);
  return text.find(row) != std::string::npos;
}

void AppLog::forget(const char* server) {
  drop(says, ' ', server, "__");
  if (drop(text, '@', server, " ")) owed = true;
}

void AppLog::ran(uint32_t day, const char* server, const char* tool) {
  trim(day);
  char row[kRow], line[kRow + 24];
  const size_t n = rowOf(row, server, tool, 'n');
  const char* mark = "cnr";   // two names that read alike: never the mildest
  do row[n - 2] = *mark;
  while (says.find(row) == std::string::npos && *++mark);
  if (*mark == 'r') return;
  if (!*mark) row[n - 2] = 'n';
  unsigned long count = 1;
  const size_t end = text.rfind(row);
  if (end != std::string::npos) {
    const size_t at = text.rfind('\n', end) + 1;
    char* rest;
    if (std::strtoul(&text[at], &rest, 10) == day) {   // today's row: it moves to the end
      count += std::strtoul(rest, nullptr, 10);
      text.erase(at, end + n - at);
    }
  }
  std::snprintf(line, sizeof(line), "%lu %lu%s", (unsigned long)day, count, row);
  text += line;
  owed = true;
  trim(day);
}

void AppLog::trim(uint32_t today) {
  for (size_t at = 0; at < text.size();) {
    if (today && text[at] == '0') {   // counted before the clock was known
      text.replace(at, 1, std::to_string(today));
      owed = true;
    }
    const size_t next = text.find('\n', at) + 1;
    const uint32_t day = (uint32_t)std::strtoul(&text[at], nullptr, 10);   // 0: a server's checksum, or the clock is not known yet
    if (text.size() > kMaxBytes ? text[at] != '@' : day && day + kKeepDays <= today) text.erase(at, next - at);
    else at = next;
  }
}

}  // namespace orch
}  // namespace nimbus

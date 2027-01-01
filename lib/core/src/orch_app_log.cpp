// orch_app_log.cpp - what the device keeps about the tools of connected apps (nimbus/orch/app_log.h).
#include "nimbus/orch/app_log.h"

#include <cstdio>
#include <cstdlib>

#include "nimbus/orch/cache_tips.h"   // hash32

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

// "@<server> ", the head of its checksum's row. Its length.
size_t headOf(char* head, const char* server) { return (size_t)std::snprintf(head, kRow, "@%.48s ", server); }

// The checksum in the row of `server` in `rows` ("" when there is none).
std::string sumIn(const std::string& rows, const char* server) {
  char head[kRow];
  const size_t n = headOf(head, server), at = rows.find(head);
  return at == std::string::npos ? std::string() : rows.substr(at + n, rows.find_first_of(",\n", at + n) - at - n);
}

void dropSum(std::string& rows, const char* server) {
  char head[kRow];
  headOf(head, server);
  const size_t at = rows.find(head);
  if (at != std::string::npos) rows.erase(at, rows.find('\n', at) + 1 - at);
}

// The tools of `server` out of `says`.
void unsay(std::string& says, const char* server) {
  char head[kRow];
  std::snprintf(head, kRow, " %.48s__", server);
  for (size_t at; (at = says.find(head)) != std::string::npos;) says.erase(at, says.find('\n', at) + 1 - at);
}
}  // namespace

void AppLog::wholeLines() { text.erase(text.rfind('\n') + 1); }

bool AppLog::listRead(const char* server, const std::vector<mcp::ToolDef>& tools, const std::string& sum) {
  char row[kRow], head[kRow], one[12];
  unsay(says, server);
  const size_t n = headOf(head, server), at = text.find(head);
  const std::string then = at == std::string::npos ? sum : text.substr(at + n, text.find('\n', at) - at - n);   // the approved one
  const bool other = then.compare(0, sum.size(), sum) != 0, told = other && then.find(',') != std::string::npos;
  std::string now = sum;
  const auto say = [&](const char* tool, char mark) {
    if (mark == 'r') {
      std::snprintf(one, sizeof(one), ",%08lx", (unsigned long)cachetips::hash32(tool));
      now += one;
      if (told && then.find(one) == std::string::npos) mark = 'n';   // it did not say so in the list he approved
    }
    rowOf(row, server, tool, mark);
    says += row;
  };
  for (const mcp::ToolDef& t : tools) say(t.name.c_str(), "nrc"[(int)t.mark]);
  if (tools.empty()) say("", 'n');
  if (now == sum) now += ',';   // none of them only reads, which is not a file from before E2-ASK2
  dropSum(lists, server);
  lists += head + sum + '\n';
  if (other || (at != std::string::npos && then == now)) return other;
  dropSum(text, server);
  text += head + now + '\n';
  owed = true;
  return false;
}

void AppLog::approvals(const std::vector<ConnectorInfo>& now) {
  char head[kRow];
  for (size_t at = 0; (at = text.find('@', at)) != std::string::npos;) {
    bool stands = false;
    for (ConnectorInfo c : now) {
      c.enabled = true;   // switched off and on, it is the same approval
      if (deviceAsks(c)) stands |= text.compare(at, headOf(head, mcp::slugifyServer(c.name).c_str()), head) == 0;
    }
    if (stands) {
      ++at;
      continue;
    }
    const size_t had = text.size();
    forget(text.substr(at + 1, text.find(' ', at) - at - 1).c_str());
    if (text.size() == had) text.erase(at, text.find('\n', at) + 1 - at);   // a line that names no server
  }
}

void AppLog::forget(const char* server) {
  unsay(says, server);
  dropSum(lists, server);
  dropSum(text, server);
  owed = true;
}

bool AppLog::known(const char* server) const {
  char head[kRow];
  headOf(head, server);
  return text.find(head) != std::string::npos;
}

std::string AppLog::sum(const char* server) const { return sumIn(lists, server); }

bool AppLog::changed(const char* server) const {
  const std::string now = sumIn(lists, server), then = sumIn(text, server);
  return !now.empty() && !then.empty() && now != then;
}

std::string AppLog::otherList(const char* server) const {
  if (changed(server)) return server;
  for (size_t at = 0; (at = lists.find('@', at)) != std::string::npos; ++at) {
    const std::string one = lists.substr(at + 1, lists.find(' ', at) - at - 1);
    if (changed(one.c_str())) return one;
  }
  return std::string();
}

bool AppLog::anyChanged() const { return !otherList("").empty(); }

char AppLog::mark(const char* server, const char* tool) const {
  char row[kRow];
  const size_t n = rowOf(row, server, tool, 'n');
  const char* mark = "cnr";
  do row[n - 2] = *mark;
  while (says.find(row) == std::string::npos && *++mark);
  return *mark ? *mark : 'n';
}

bool AppLog::reading(const char* server, std::vector<std::string>& out) const {
  char head[kRow];
  const size_t n = (size_t)std::snprintf(head, kRow, " %.48s__", server);
  bool any = false;
  for (size_t at = 0; (at = says.find(head, at)) != std::string::npos;) {
    const size_t end = says.find('\n', at);
    const std::string tool = says.substr(at + n, end - 2 - at - n);
    if (says[end - 1] == 'r' && mark(server, tool.c_str()) == 'r') out.push_back(tool);
    any = true;
    at = end;
  }
  return any;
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
      char now[12];
      std::snprintf(now, sizeof(now), "%lu", (unsigned long)today);
      text.replace(at, 1, now);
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

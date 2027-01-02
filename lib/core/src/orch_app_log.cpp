// orch_app_log.cpp - what the device keeps about the tools of connected apps (nimbus/orch/app_log.h).
#include "nimbus/orch/app_log.h"

#include <algorithm>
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

// The whole row of `server` in `rows` behind its name ("" when there is none).
std::string rowIn(const std::string& rows, const char* server) {
  char head[kRow];
  const size_t n = headOf(head, server), at = rows.find(head);
  return at == std::string::npos ? std::string() : rows.substr(at + n, rows.find('\n', at) - at - n);
}

// A row's part for one tool: ",<checksum of its name>" of one that only reads, ";<checksum of all of it>" of each.
std::string readsPart(const std::string& tool) {
  char one[12];
  std::snprintf(one, sizeof(one), ",%08lx", (unsigned long)cachetips::hash32(tool.c_str()));
  return one;
}
std::string wholePart(const mcp::ToolDef& t) {
  char one[12];
  const std::string all = t.name + '\n' + "nrc"[(int)t.mark] + '\n' + t.description + '\n' + t.inputSchemaJson;
  std::snprintf(one, sizeof(one), ";%04lx", (unsigned long)(cachetips::hash32(all.c_str()) & 0xFFFF));
  return one;
}

void dropSum(std::string& rows, const char* server) {
  char head[kRow];
  headOf(head, server);
  const size_t at = rows.find(head);
  if (at != std::string::npos) rows.erase(at, rows.find('\n', at) + 1 - at);
}

// Takes the tools of `server` out of `says`, and returns their rows.
std::string unsay(std::string& says, const char* server) {
  char head[kRow];
  std::string had;
  std::snprintf(head, kRow, " %.48s__", server);
  for (size_t at; (at = says.find(head)) != std::string::npos;) {
    const size_t n = says.find('\n', at) + 1 - at;
    had.append(says, at, n);
    says.erase(at, n);
  }
  return had;
}
}  // namespace

// The server a row of `rows` at `at` is of ("@<server> ...").
static std::string serverAt(const std::string& rows, size_t at) { return rows.substr(at + 1, rows.find(' ', at) - at - 1); }

void AppLog::load(const std::string& file, const std::string& tools) {
  text.insert(0, file, 0, file.rfind('\n') + 1);   // whole lines; a count made since stands behind them
  lists.clear(), says.clear();
  std::vector<std::string> servers;   // the head of a row of each
  const auto ofOne = [&](const std::string& row) {
    for (const std::string& s : servers)
      if (row.rfind(s, 0) == 0 && row.size() > s.size() + 2) return true;
    return false;
  };
  for (size_t at = 0, end; (end = tools.find('\n', at)) != std::string::npos; at = end + 1) {
    const std::string row = tools.substr(at, end + 1 - at), server = row[0] == '@' ? serverAt(row, 0) : std::string();
    if (row[0] == '@' && !sumIn(text, server.c_str()).empty()) lists += row, servers.push_back(" " + server + "__");   // none without an approval
    else if (ofOne(row)) says += row;
  }
}

bool AppLog::listRead(const char* server, const std::vector<mcp::ToolDef>& tools, const std::string& sum) {
  char row[kRow], head[kRow];
  headOf(head, server);
  const std::string had = says, hadList = rowIn(lists, server), then = rowIn(text, server);   // `then`: the approved one
  const bool other = !then.empty() && then.compare(0, sum.size(), sum) != 0, told = other && then.find(',') != std::string::npos;
  std::string now = sum, whole, rows;
  for (const mcp::ToolDef& t : tools) {
    char mark = "nrc"[(int)t.mark];
    const std::string one = readsPart(t.name);
    if (mark == 'r') now += one;
    if (mark == 'r' && told && then.find(one) == std::string::npos) mark = 'n';   // it did not say so in the list he approved
    whole += wholePart(t);
    rowOf(row, server, t.name.c_str(), mark);
    rows += row;
  }
  rowOf(row, server, "", 'n');
  if (tools.empty()) rows = row;
  if (now == sum) now += ',';   // none of them only reads, which is not a file from before E2-ASK2
  now += whole;
  if (unsay(says, server) == rows && hadList == now) {
    says = had;   // the same as before: nothing moves, and nothing is written
  } else {
    dropSum(lists, server);
    lists += head + now + '\n';
    says += rows;
    toolsOwed = true;
  }
  if (other || then == now) return other;
  dropSum(text, server);
  text += head + now + '\n';
  owed = true;
  return false;
}

// The server of the first row of `rows` from `at` on that none of `now` stands for; `at` is its place then.
static bool goneIn(const std::string& rows, const std::vector<ConnectorInfo>& now, size_t& at, std::string& server) {
  char head[kRow];
  for (; (at = rows.find('@', at)) != std::string::npos; ++at) {
    bool stands = false;
    for (ConnectorInfo c : now) {
      c.enabled = true;   // switched off and on, it is the same approval
      if (deviceAsks(c)) stands |= rows.compare(at, headOf(head, mcp::slugifyServer(c.name).c_str()), head) == 0;
    }
    if (stands) continue;
    server = serverAt(rows, at);
    return true;
  }
  return false;
}

void AppLog::approvals(const std::vector<ConnectorInfo>& now) {
  std::string server;
  for (std::string* const rows : {&text, &lists})
    for (size_t at = 0; goneIn(*rows, now, at, server);) {
      const size_t had = rows->size();
      forget(server.c_str());
      if (rows->size() == had) rows->erase(at, rows->find('\n', at) + 1 - at);   // a line that names no server
    }
}

void AppLog::forget(const char* server) {
  (void)unsay(says, server);
  dropSum(lists, server);
  dropSum(text, server);
  owed = toolsOwed = true;
}

void AppLog::accept(const char* server) {
  const std::string now = rowIn(lists, server);
  if (now.empty()) return forget(server);
  char row[kRow], head[kRow];
  const size_t n = (size_t)std::snprintf(row, kRow, " %.48s__", server);
  for (size_t at = 0; (at = says.find(row, at)) != std::string::npos; ++at) {
    const size_t end = says.find('\n', at);
    if (now.find(readsPart(says.substr(at + n, end - 2 - at - n))) != std::string::npos) says[end - 1] = 'r';   // what it said of itself counts now
  }
  headOf(head, server);
  dropSum(text, server);
  text += head + now + '\n';
  dropSum(lists, server);
  owed = toolsOwed = true;
}

bool AppLog::known(const char* server) const { return !rowIn(text, server).empty() && !rowIn(lists, server).empty(); }

std::string AppLog::sum(const char* server) const {
  const std::string now = sumIn(lists, server);
  return now.empty() ? sumIn(text, server) : now;
}

std::vector<std::string> AppLog::news(const char* server) const {
  std::vector<std::string> out;
  const std::string now = rowIn(lists, server), then = rowIn(text, server);
  size_t part = now.find(';'), at = 0;
  if (then.find(';') == std::string::npos) return out;   // approved before the parts were kept
  char head[kRow];
  const size_t n = (size_t)std::snprintf(head, kRow, " %.48s__", server);
  for (; part != std::string::npos && (at = says.find(head, at)) != std::string::npos; part = now.find(';', part + 1)) {
    const size_t end = says.find('\n', at);
    if (then.find(now.substr(part, 5)) == std::string::npos) out.push_back(says.substr(at + n, end - 2 - at - n));
    at = end;
  }
  return out;
}

bool AppLog::changed(const char* server) const {
  const std::string now = sumIn(lists, server), then = sumIn(text, server);
  return !now.empty() && !then.empty() && now != then;
}

std::string AppLog::otherList(const char* server) const {
  if (changed(server)) return server;
  for (size_t at = 0; (at = lists.find('@', at)) != std::string::npos; ++at) {
    const std::string one = serverAt(lists, at);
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

// The tools of `server` in `says` that Nimbus calls `tool`, by the app's own names. A name of 64 B may be cut there.
static std::vector<std::string> ownNames(const std::string& says, const char* server, const std::string& tool) {
  std::vector<std::string> out;
  char head[kRow];
  const size_t n = (size_t)std::snprintf(head, kRow, " %.48s__", server);
  for (size_t at = 0, end; (at = says.find(head, at)) != std::string::npos; at = end) {
    end = says.find('\n', at);
    const std::string own = says.substr(at + n, end - 2 - at - n), name = mcp::slugifyServer(own);
    if (!own.empty() && (own.size() < 64 ? tool == name : tool.compare(0, name.size(), name) == 0)) out.push_back(own);
  }
  return out;
}

bool AppLog::reads(const char* server, const char* tool) const {
  const std::vector<std::string> own = ownNames(says, server, tool);
  return !own.empty() && std::all_of(own.begin(), own.end(), [&](const std::string& o) { return mark(server, o.c_str()) == 'r'; });
}

bool AppLog::lets(const char* server, const char* tool, const std::vector<std::string>& ticked) const {
  const std::vector<std::string> own = ownNames(says, server, tool);
  return !own.empty() && std::all_of(own.begin(), own.end(), [&](const std::string& o) { return std::find(ticked.begin(), ticked.end(), o) != ticked.end(); });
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

std::vector<std::string> AppLog::named(const char* server, bool given) const {
  std::vector<std::string> out;
  char head[kRow];
  const size_t n = (size_t)std::snprintf(head, kRow, " %.48s__", server);
  for (size_t at = 0, end; (at = says.find(head, at)) != std::string::npos; at = end) {
    end = says.find('\n', at);
    const std::string tool = says.substr(at + n, end - 2 - at - n);   // "": the row of an empty list; 64 B: it may be cut
    if (!tool.empty() && tool.size() < 64 && !(given && mark(server, tool.c_str()) == 'r')) out.push_back(tool);
  }
  return out;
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

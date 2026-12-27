#include "nimbus/orch/capture.h"

#include <algorithm>
#include <cctype>
#include <limits>

#include "nimbus/orch/file_aids.h"    // join
#include "nimbus/orch/file_store.h"   // FileStore::validSegment + Limits

namespace nimbus {
namespace orch {

bool captureFitsCap(size_t have, size_t add, size_t cap) {
  if (have > cap) return false;                 // already over (defensive)
  return add <= cap - have;                     // no addition, no overflow
}

CaptureVerdict captureVerdict(int httpCode, size_t bytes, size_t expected,
                              bool cleanEof, bool writeErr) {
  CaptureVerdict v;
  if (writeErr) { v.reason = "write error / too large"; return v; }
  if (httpCode != 200) {
    v.reason = httpCode ? ("HTTP " + std::to_string(httpCode)) : std::string("no response");
    return v;
  }
  if (bytes == 0) { v.reason = "empty file"; return v; }
  // A truncated body (deadline instead of EOF, or short of the declared length) is
  // NOT a saved file - the head must not report a partial download as complete.
  const bool complete = cleanEof &&
      (expected == std::numeric_limits<size_t>::max() || bytes == expected);
  if (!complete) {
    v.reason = "download truncated (" + std::to_string(bytes) + " of " +
               (expected == std::numeric_limits<size_t>::max() ? std::string("?")
                                                               : std::to_string(expected)) +
               " bytes)";
    return v;
  }
  v.ok = true;
  return v;
}

namespace {

using aids::detail::join;

// Provider-supplied ids ride the request line verbatim: a CR/LF, a space or a "/" smuggled through a parsed response must never
// rewrite the request that carries the key.
bool safeFileId(const std::string& id) {
  if (id.empty() || id.size() > 64 || id.find_first_not_of('.') == std::string::npos) return false;   // "..": another path
  for (char c : id)
    if (!std::isalnum((unsigned char)c) && c != '-' && c != '_' && c != '.') return false;
  return true;
}

// Lowercased extension of a name ("chart.PDF" -> "pdf"), "" when there is none (a dot in a run of words is not one).
std::string extOf(const std::string& n) {
  const size_t dot = n.find_last_of('.');
  if (dot == std::string::npos || dot + 1 >= n.size()) return std::string();
  std::string e = n.substr(dot + 1);
  for (char& c : e) c = (char)std::tolower((unsigned char)c);
  for (char c : e)
    if (!std::isalnum((unsigned char)c)) return std::string();
  return e;
}

// What stands before the last '.', in letters a file name may hold ("Trading Report.pdf" -> "Trading_Report").
std::string stemOf(const std::string& n) {
  std::string clean = n.substr(0, n.find_last_of('.'));
  for (char& c : clean)
    if (!std::isalnum((unsigned char)c) && c != '-' && c != '_' && c != '.') c = '_';
  return clean.substr(std::min(clean.size(), clean.find_first_not_of('.')));   // no leading dot
}

}  // namespace

CaptureSource captureSource(const std::string& backend, const std::string& fileId) {
  CaptureSource s;
  const size_t slash = fileId.find('/');
  const bool openai = backend == "openai";
  if (!openai && backend != "mistral" && backend != "anthropic") return s;
  if (openai && slash == std::string::npos) return s.why = "bad file ref from provider", s;
  const std::string file = openai ? fileId.substr(slash + 1) : fileId;
  if (!safeFileId(file) || (openai && !safeFileId(fileId.substr(0, slash)))) return s.why = "bad file id from provider", s;
  s.anthropic = backend == "anthropic";
  s.host = openai ? "api.openai.com" : s.anthropic ? "api.anthropic.com" : "api.mistral.ai";
  s.path = openai ? join({"/v1/containers/", fileId.substr(0, slash), "/files/", file, "/content"}) : join({"/v1/files/", file, "/content"});
  return s;
}

std::string captureName(const std::string& nameHint, const std::string& fileName, const std::string& tag, unsigned n) {
  std::string ext = extOf(fileName);
  if (ext.empty()) ext = extOf(nameHint);
  if (ext.empty()) ext = "bin";
  std::string stem = stemOf(nameHint.empty() ? fileName : nameHint);
  if (stem.empty()) stem = "file_" + tag;
  const std::string own = stemOf(fileName);
  const std::string behind = !n ? std::string() : "-" + (n == 1 && !own.empty() ? own.substr(0, 20) : std::to_string(n + 1));
  const size_t maxLen = FileStore::Limits{}.maxNameLen;   // 48
  const size_t rest = behind.size() + ext.size() + 1;
  if (rest < maxLen && stem.size() > maxLen - rest) stem.resize(maxLen - rest);
  std::string out = join({stem, behind, ".", ext});
  if (!FileStore::validSegment(out, maxLen)) {
    out = join({"file-", tag, behind, ".", ext});                 // last resort, always valid
    if (out.size() > maxLen) out = join({"file", behind, ".", ext.substr(0, 8)});
  }
  return out;
}

}  // namespace orch
}  // namespace nimbus

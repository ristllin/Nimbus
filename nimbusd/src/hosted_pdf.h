#pragma once
#include <ArduinoJson.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <functional>
#include <string>

#include "hosted_names.h"
#include "nimbus/harness/plain/texts.h"   // kPdfLost
#include "nimbus/orch/file_search.h"      // namesPdf
#include "nimbus/orch/path_rules.h"
#include "nimbus/orch/pdf_writer.h"
#include "nimbus/orch/place_words.h"   // thePage
#include "nimbus/orch/tool_registry.h"
#include "posix_files.h"

// hosted_pdf - pdf_write on a hosted instance (lane E2-HAB1): a PDF of text and tables from the portable writer the device
// has (nimbus/orch/pdf_writer.h), stored like any other file. It needs no key and costs nothing. A name that is taken gets
// a number: one of the same name is replaced only where the call says so, and only the person's own. Markdown that the
// writer does not know is taken off first (pdfMarks). A PDF with pictures or another alphabet is run_code's (hosted_code.h).
namespace nimbusd {

namespace pdf_out {
namespace tool_descriptions {
inline constexpr char kPdfWrite[] =
    "Write a PDF at path (project/name) from a title and text in light Markdown (# headings, - bullets, | table "
    "| rows |); text and tables only, no cost. Latin letters only; at most 40 pages and 48 KB of text. A name that "
    "is taken gets a number; if_exists replace writes over one's own. Returns the stored path.";
inline constexpr char kSchema[] =
    R"({"type":"object","properties":{"path":{"type":"string"},"title":{"type":"string"},"text":{"type":"string"},"if_exists":{"type":"string","enum":["replace"]}},"required":["path","text"]})";
}  // namespace tool_descriptions
namespace tool_results {
inline constexpr char kNotAPath[] = " is not project/name";
inline constexpr char kReadOnly[] = " is read-only here";
inline constexpr char kOthers[] = " belongs to someone else here";
inline constexpr char kIfExists[] = "not written: if_exists takes replace alone";
// The letters it lost, first a few of them; then, where code can be run, what makes such a file.
inline constexpr char kNoLetters[] = "not written: its font has Latin letters only, and most letters here would print as ? (";
inline constexpr char kByCode[] = "; run_code makes a PDF in any alphabet its sandbox has a font for";
inline constexpr char kSaved[] = "[file saved: ";
inline constexpr char kPages[] = " pages)";
inline constexpr char kReplaced[] = "; replaced the one of that name";
inline constexpr char kTaken[] = " was there already and stays as it was";
inline constexpr char kNotSent[] = "\nNot sent yet: this path works with send, kind file.";
inline constexpr char kInFiles[] = "\nIt is in the Files list on ";
}  // namespace tool_results
}  // namespace pdf_out

struct PdfToolDeps {
  PosixFiles* files = nullptr;
  std::function<bool(const nimbus::orch::Principal&, size_t bytes, std::string& err)> roomFor;   // null: always
  std::function<bool()> sends;   // this chat gets a file by send; null: no
  std::function<bool()> code;    // run_code is there now; null: no
};

// One line without the marks that the writer would print as they are: **bold**, *italic*, `code`, [a](link) as "a (link)".
// A star counts only where a word begins and ends with it, so that 2 * 3 and a*b stay.
class PdfInline {
 public:
  explicit PdfInline(const std::string& s) : s_(s) {}
  std::string text() {
    while (i_ < s_.size()) {
      const char c = s_[i_];
      const size_t n = c == '*' || c == '`' ? run(i_) : 1;
      if ((c == '`' && code(n)) || (c == '*' && stars(n)) || (c == '[' && link())) continue;
      out_.append(s_, i_, n);
      i_ += n;
    }
    return std::move(out_);
  }

 private:
  bool word(size_t i) const { return i < s_.size() && (std::isalnum(uint8_t(s_[i])) || uint8_t(s_[i]) >= 0x80); }
  bool space(size_t i) const { return i >= s_.size() || s_[i] == ' ' || s_[i] == '\t'; }
  size_t run(size_t i) const { return std::min(s_.find_first_not_of(s_[i], i), s_.size()) - i; }
  static std::string plain(const std::string& s) { return PdfInline(s).text(); }

  // Each of the three: the mark at i_ with what it holds is written and passed; false: no such mark begins here.
  bool code(size_t n) {
    const size_t to = s_.find(std::string(n, '`'), i_ + n);
    if (to == std::string::npos) return false;
    out_ += s_.substr(i_ + n, to - i_ - n);
    i_ = to + n;
    return true;
  }
  bool endsStars(size_t at, size_t n) const { return run(at) == n && !space(at - 1) && (n > 1 || !word(at + n)); }
  bool stars(size_t n) {
    if (n > 3 || none_[n] || space(i_ + n) || (i_ && word(i_ - 1))) return false;
    size_t to = s_.find('*', i_ + n);
    while (to < s_.size() && !endsStars(to, n)) to = s_.find('*', to + run(to));
    none_[n] = to >= s_.size();
    if (none_[n]) return false;
    out_ += plain(s_.substr(i_ + n, to - i_ - n));
    i_ = to + n;
    return true;
  }
  bool link() {
    const size_t mid = s_.find(']', i_);
    if (mid == std::string::npos || s_.compare(mid, 2, "](") != 0) return false;
    const size_t end = s_.find(')', mid);
    if (end == std::string::npos) return false;
    const std::string text = plain(s_.substr(i_ + 1, mid - i_ - 1)), to = s_.substr(mid + 2, end - mid - 2);
    out_ += text;
    if (!to.empty() && to != text) out_ += text.empty() ? to : " (" + to + ")";
    i_ = end + 1;
    return true;
  }

  const std::string s_;
  std::string out_;
  size_t i_ = 0;
  bool none_[4] = {};   // no end was found for so many stars: none comes later
};
inline std::string pdfInline(const std::string& s) { return PdfInline(s).text(); }

// A line between two fences, as it was: a sign of no width keeps the writer from reading a mark there, and it is indented.
inline std::string pdfFenced(const std::string& line, size_t indent) {
  std::string spaces;
  for (size_t i = 0; i < indent; ++i) spaces += "\xC2\xA0";
  return "\xE2\x80\x8B" + spaces + line;
}
// A table's row cell by cell: no pair of marks reaches over a border.
inline std::string pdfRow(const std::string& line) {
  std::string out;
  for (size_t a = 0; a < line.size();) {
    const size_t b = std::min(line.find('|', a), line.size());
    out += pdfInline(line.substr(a, b - a)) + (b < line.size() ? "|" : "");
    a = b + 1;
  }
  return out;
}
// A rule across the page: three or more of one of these signs and nothing else.
inline bool pdfRule(const std::string& line) {
  return line.size() >= 3 && (line[0] == '-' || line[0] == '*' || line[0] == '_') && line.find_first_not_of(line[0]) == std::string::npos;
}
// Any other line: a quote's mark and a rule are gone, a heading further down is the smallest the writer has.
inline std::string pdfLine(std::string line) {
  while (!line.empty() && line[0] == '>') line.erase(0, line.size() > 1 && line[1] == ' ' ? 2 : 1);
  const size_t level = std::min(line.find_first_not_of('#'), line.size());
  if (level > 3 && level < line.size() && line[level] == ' ') line.erase(0, level - 3);
  if (pdfRule(line)) return std::string();
  if (!line.empty() && line[0] == '|') return pdfRow(line);
  const size_t from = line.compare(0, 2, "* ") == 0 ? 2 : 0;
  return line.substr(0, from) + pdfInline(line.substr(from));
}
// The whole text without its fences (pdfFenced) and the marks of its other lines (pdfLine).
inline std::string pdfMarks(const std::string& text) {
  std::string out;
  bool fenced = false;
  for (size_t at = 0; at <= text.size();) {
    const size_t end = std::min(text.find('\n', at), text.size());
    std::string line = text.substr(at, end - at);
    at = end + 1;
    const size_t indent = std::min(line.find_first_not_of(" \t"), line.size());
    line.erase(0, indent);
    line.erase(line.find_last_not_of(" \t\r") + 1);
    if (line.compare(0, 3, "```") == 0) {
      fenced = !fenced;
      continue;
    }
    out += (fenced && !line.empty() ? pdfFenced(line, indent) : pdfLine(line)) + "\n";
  }
  if (!out.empty()) out.pop_back();
  return out;
}
// Letters that the writer's font has, Latin ones with their accents.
inline size_t pdfLetters(const std::string& s) {
  size_t n = 0;
  for (const char c : s) n += std::isalpha(uint8_t(c)) || (uint8_t(c) >= 0xC3 && uint8_t(c) <= 0xC5);
  return n;
}

// The result's words on a PDF that is stored. `taken`: the path it was asked for, when a file has it.
inline std::string pdfSaved(const nimbus::orch::StorePath& sp, const nimbus::orch::PdfResult& r, bool replaced, const std::string& taken, bool sends) {
  namespace tr = pdf_out::tool_results;
  std::string text = tr::kSaved + sp.str() + "] (" + std::to_string(r.pages) + (r.pages == 1 ? " page)" : tr::kPages);
  if (replaced) text += tr::kReplaced;
  if (!taken.empty()) text += "; " + taken + tr::kTaken;
  if (r.lost) {
    char lost[160];
    std::snprintf(lost, sizeof lost, agent::plain::texts::tool_results::kPdfLost, unsigned(r.lost), r.lostChars.c_str());
    text += lost;
  }
  return text + (sends ? std::string(tr::kNotSent) : std::string(tr::kInFiles) + nimbus::orch::thePage() + ".");
}

// Where a PDF may go: the path that was asked for, or why it can't.
struct PdfPlace {
  nimbus::orch::StorePath at;
  bool over = false;   // the call says that the file of that name is replaced
  std::string why;
};
inline PdfPlace pdfPlace(ArduinoJson::JsonObjectConst a) {
  namespace o = nimbus::orch;
  namespace tr = pdf_out::tool_results;
  PdfPlace p;
  const std::string asked = a["path"] | "", over = a["if_exists"] | "";
  p.at = o::storePathFor(o::namesPdf(asked) ? asked : asked + ".pdf");
  if (!p.at.ok() || asked.back() == '/') return p.why = asked + tr::kNotAPath, p;
  p.at.name = keptName(p.at.name, "document");
  p.over = !over.empty();
  if (!o::pathRuleFor(p.at.project, p.at.name).writable) p.why = p.at.str() + tr::kReadOnly;
  else if (p.over && over != "replace") p.why = tr::kIfExists;
  return p;
}

// The PDF itself, in `bytes`, or why there is none.
inline nimbus::orch::PdfResult pdfBytes(const PdfToolDeps& d, const std::string& title, const std::string& text, std::string& bytes) {
  namespace tr = pdf_out::tool_results;
  const nimbus::orch::PdfLimits limits;
  nimbus::orch::PdfResult r = nimbus::orch::writePdf(title, text.size() > limits.maxInput ? text : pdfMarks(text), [&bytes](const char* p, size_t n) {
    bytes.append(p, n);
    return true;
  }, limits);
  if (r.ok && r.lost > pdfLetters(title) + pdfLetters(text)) {
    r.ok = false;
    r.error = tr::kNoLetters + r.lostChars + ")" + (d.code && d.code() ? tr::kByCode : "");
  }
  return r;
}

inline nimbus::orch::ToolResult writeHostedPdf(const PdfToolDeps& d, ArduinoJson::JsonObjectConst a, const nimbus::orch::Principal& who) {
  namespace o = nimbus::orch;
  PdfPlace to = pdfPlace(a);
  o::StorePath& sp = to.at;
  if (!to.why.empty()) return o::ToolResult::fail(to.why);
  std::string bytes, err;
  const o::PdfResult r = pdfBytes(d, pdfInline(a["title"] | ""), a["text"] | "", bytes);
  if (!r.ok) return o::ToolResult::fail(r.error);
  if (d.roomFor && !d.roomFor(who, bytes.size(), err)) return o::ToolResult::fail(err);
  std::lock_guard<std::recursive_mutex> g(d.files->mutex());   // whose the one of that name is, and the write beside or over it
  const o::FileEntry* had = d.files->toolsIndex().find(sp.project, sp.name);
  if (had && !d.files->toolsIndex().ownedBy(*had, who.ns, who.owner)) return o::ToolResult::fail(sp.str() + pdf_out::tool_results::kOthers);
  const bool replaces = had && to.over;
  const std::string owner = replaces ? o::plainCopy(had->owner) : who.ns, taken = had && !replaces ? sp.str() : std::string();
  if (!replaces) sp.name = freeName(*d.files, sp.project, sp.name, who.owner);
  if (!d.files->put(sp.project, sp.name, bytes, err, owner)) return o::ToolResult::fail(err);
  return o::ToolResult::ok(pdfSaved(sp, r, replaces, taken, d.sends && d.sends()));
}

inline void registerHostedPdf(nimbus::orch::ToolRegistry& reg, PdfToolDeps deps) {
  if (!deps.files) return;
  reg.add(
      "pdf_write", pdf_out::tool_descriptions::kPdfWrite,
      [deps](ArduinoJson::JsonObjectConst a, const nimbus::orch::Principal& who) { return writeHostedPdf(deps, a, who); },
      pdf_out::tool_descriptions::kSchema);
}

}  // namespace nimbusd

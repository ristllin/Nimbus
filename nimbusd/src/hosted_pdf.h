#pragma once
#include <ArduinoJson.h>

#include <cstdio>
#include <functional>
#include <string>

#include "nimbus/harness/plain/texts.h"   // kPdfLost
#include "nimbus/orch/file_search.h"      // namesPdf
#include "nimbus/orch/path_rules.h"
#include "nimbus/orch/pdf_writer.h"
#include "nimbus/orch/place_words.h"   // thePage
#include "nimbus/orch/tool_registry.h"
#include "posix_files.h"

// hosted_pdf - pdf_write on a hosted instance (lane E2-HAB1): a PDF of text and tables from the portable writer the device
// has (nimbus/orch/pdf_writer.h), stored like any other file. It needs no key and costs nothing. One of the same name is
// replaced when it is the person's own. A PDF with pictures or another alphabet is run_code's (hosted_code.h).
namespace nimbusd {

namespace pdf_out {
namespace tool_descriptions {
inline constexpr char kPdfWrite[] =
    "Write a PDF at path (project/name) from a title and text in light Markdown (# headings, - bullets, | table "
    "| rows |); text and tables only, no cost. Returns the stored path.";
inline constexpr char kSchema[] =
    R"({"type":"object","properties":{"path":{"type":"string"},"title":{"type":"string"},"text":{"type":"string"}},"required":["path","text"]})";
}  // namespace tool_descriptions
namespace tool_results {
inline constexpr char kNotAPath[] = " is not project/name";
inline constexpr char kReadOnly[] = " is read-only here";
inline constexpr char kOthers[] = " belongs to someone else here";
inline constexpr char kSaved[] = "[file saved: ";
inline constexpr char kPages[] = " pages)";
inline constexpr char kReplaced[] = "; replaced the one of that name";
inline constexpr char kNotSent[] = "\nNot sent yet: this path works with send, kind file.";
inline constexpr char kInFiles[] = "\nIt is in the Files list on ";
}  // namespace tool_results
}  // namespace pdf_out

struct PdfToolDeps {
  PosixFiles* files = nullptr;
  std::function<bool(const nimbus::orch::Principal&, size_t bytes, std::string& err)> roomFor;   // null: always
  std::function<bool()> sends;   // this chat gets a file by send; null: no
};

// The result's words on a PDF that is stored.
inline std::string pdfSaved(const nimbus::orch::StorePath& sp, const nimbus::orch::PdfResult& r, bool replaced, bool sends) {
  namespace tr = pdf_out::tool_results;
  std::string text = tr::kSaved + sp.str() + "] (" + std::to_string(r.pages) + (r.pages == 1 ? " page)" : tr::kPages);
  if (replaced) text += tr::kReplaced;
  if (r.lost) {
    char lost[160];
    std::snprintf(lost, sizeof lost, agent::plain::texts::tool_results::kPdfLost, unsigned(r.lost), r.lostChars.c_str());
    text += lost;
  }
  return text + (sends ? std::string(tr::kNotSent) : std::string(tr::kInFiles) + nimbus::orch::thePage() + ".");
}

inline nimbus::orch::ToolResult writeHostedPdf(const PdfToolDeps& d, ArduinoJson::JsonObjectConst a, const nimbus::orch::Principal& who) {
  namespace o = nimbus::orch;
  namespace tr = pdf_out::tool_results;
  const std::string asked = a["path"] | "";
  const o::StorePath sp = o::storePathFor(o::namesPdf(asked) ? asked : asked + ".pdf");
  if (!sp.ok()) return o::ToolResult::fail(asked + tr::kNotAPath);
  if (!o::pathRuleFor(sp.project, sp.name).writable) return o::ToolResult::fail(sp.str() + tr::kReadOnly);
  std::string bytes, err;
  const o::PdfResult r = o::writePdf(a["title"] | "", a["text"] | "", [&bytes](const char* p, size_t n) {
    bytes.append(p, n);
    return true;
  });
  if (!r.ok) return o::ToolResult::fail(r.error);
  if (d.roomFor && !d.roomFor(who, bytes.size(), err)) return o::ToolResult::fail(err);
  std::lock_guard<std::recursive_mutex> g(d.files->mutex());   // whose the one of that name is, and the write over it
  const o::FileEntry* had = d.files->toolsIndex().find(sp.project, sp.name);
  const bool replaces = had != nullptr;
  if (had && !d.files->toolsIndex().ownedBy(*had, who.ns, who.owner)) return o::ToolResult::fail(sp.str() + tr::kOthers);
  const std::string owner = had ? o::plainCopy(had->owner) : who.ns;
  if (!d.files->put(sp.project, sp.name, bytes, err, owner)) return o::ToolResult::fail(err);
  return o::ToolResult::ok(pdfSaved(sp, r, replaces, d.sends && d.sends()));
}

inline void registerHostedPdf(nimbus::orch::ToolRegistry& reg, PdfToolDeps deps) {
  if (!deps.files) return;
  reg.add(
      "pdf_write", pdf_out::tool_descriptions::kPdfWrite,
      [deps](ArduinoJson::JsonObjectConst a, const nimbus::orch::Principal& who) { return writeHostedPdf(deps, a, who); },
      pdf_out::tool_descriptions::kSchema);
}

}  // namespace nimbusd

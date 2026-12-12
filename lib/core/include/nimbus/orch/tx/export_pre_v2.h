#pragma once
#include <functional>
#include <string>
#include <vector>

#include "nimbus/orch/open_questions.h"
#include "nimbus/orch/scratchpad.h"

// tx/export_pre_v2.h - the earlier engine's working notes, exported once into project export-pre-v2
// (PRD section 9: "/data/openq.txt and /data/scratchpad.bin: exported once into project
// export-pre-v2"; lane E2-Z3, gap G83). Engine 2 has no scratchpad and keeps the files only for the
// way back, so the owner (and the model, with read_file) finds them there. The device glue
// (src/agent/migrate_device.cpp) writes each file when it is absent and the store is not empty.
// Pure and host-tested (test_e2_migration). The words are file headings, no instruction.
namespace nimbus {
namespace orch {
namespace tx {

inline constexpr char kScratchpadExportPath[] = "export-pre-v2/scratchpad.md";
inline constexpr char kOpenQuestionsExportPath[] = "export-pre-v2/open-questions.md";

// One-time across boots (lane E2-Z11): a marker on internal flash, outside /data/notes (which Erase
// Storage wipes), records that the export is done. It is written only when both exports were saved,
// already there or had nothing to export; a refused save leaves it unwritten, so the next boot tries
// again. With the marker the export never runs again: not after Erase Storage, not after the owner
// deleted the files.
inline constexpr char kExportPreV2MarkerPath[] = "/data/export_pre_v2.done";
enum class ExportOutcome { Empty, AlreadyThere, Saved, Refused };
inline bool exportComplete(ExportOutcome scratchpad, ExportOutcome openQuestions) {
  return scratchpad != ExportOutcome::Refused && openQuestions != ExportOutcome::Refused;
}

// E2-Z17 (G83): one export into the file store, as the device does it (migrate_device.cpp exportOne): `path` is
// project/name; nothing to export is Empty, a file already there is never written over (AlreadyThere), else the
// whole text is saved (Saved) or the store refused it (Refused, tried again at the next boot).
inline ExportOutcome exportInto(const char* path, const std::string& text,
                                const std::function<bool(const std::string& project, const std::string& name)>& exists,
                                const std::function<bool(const std::string& project, const std::string& name,
                                                         const std::string& text)>& save) {
  if (text.empty()) return ExportOutcome::Empty;
  const std::string p(path);
  const size_t slash = p.find('/');
  const std::string project = p.substr(0, slash), name = p.substr(slash + 1);
  if (exists(project, name)) return ExportOutcome::AlreadyThere;
  return save(project, name, text) ? ExportOutcome::Saved : ExportOutcome::Refused;
}

// "" for an empty scratchpad.
inline std::string scratchpadExport(const Scratchpad& sp) {
  if (sp.empty()) return std::string();
  std::string out = "# Scratchpad of the earlier engine\n";
  if (!sp.activeTask().empty()) out += "\nActive task: " + sp.activeTask() + "\n";
  const struct {
    Tier tier;
    const char* title;
  } tiers[] = {{Tier::Short, "Short term"}, {Tier::Mid, "Mid term"}, {Tier::Long, "Long term"}};
  for (const auto& t : tiers) {
    const std::vector<std::string>& items = sp.items(t.tier);
    if (items.empty()) continue;
    out += "\n## ";
    out += t.title;
    out += "\n";
    for (const std::string& i : items) out += "- " + i + "\n";
  }
  return out;
}

// "" for no open question.
inline std::string openQuestionsExport(const std::vector<OpenQEntry>& items) {
  if (items.empty()) return std::string();
  std::string out = "# Open questions of the earlier engine\n\n";
  for (const OpenQEntry& q : items) out += "- " + q.text + (q.raised ? " (asked once)\n" : "\n");
  return out;
}

}  // namespace tx
}  // namespace orch
}  // namespace nimbus

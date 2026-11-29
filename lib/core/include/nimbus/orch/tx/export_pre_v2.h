#pragma once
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

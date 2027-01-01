#pragma once
#include <cctype>
#include <random>
#include <string>

#include "nimbus/orch/own_name.h"
#include "nimbus/orch/path_rules.h"
#include "posix_files.h"

// hosted_names - the name under which Files keeps what a tool made on a hosted instance (lane E2-HAB1): hosted_code.h,
// hosted_pdf.h. Nothing that is there is ever written over by a name alone.
namespace nimbusd {

// ".docx" of "report.docx"; "" where there is none.
inline std::string endingOf(const std::string& name) {
  const size_t dot = name.rfind('.');
  return dot != std::string::npos && dot && name.size() - dot <= nimbus::orch::kStoreExtMax ? name.substr(dot) : std::string();
}
// `asked` as the store keeps it; `none` with its ending where no letter of it is left (the store's names are Latin).
inline std::string keptName(const std::string& asked, const char* none) {
  const std::string name = nimbus::orch::validSegmentFor(asked, nimbus::orch::kStoreNameMax), end = endingOf(name);
  for (size_t i = 0; i < name.size() - end.size(); ++i)
    if (std::isalnum(static_cast<unsigned char>(name[i]))) return name;
  return none + end;
}
// `name` itself while it is free, else "report-2.docx". Not `counted`: six signs drawn for it, which tell nothing of how
// many others there are.
inline std::string freeName(const PosixFiles& files, const std::string& project, std::string name, bool counted) {
  const std::string end = endingOf(name);
  std::string stem = name.substr(0, name.size() - end.size());
  if (stem.size() > nimbus::orch::kOwnStemMax) stem.resize(nimbus::orch::kOwnStemMax);
  std::random_device draw;
  for (unsigned n = 2; files.has(project + "/" + name); ++n)
    name = (counted && n < 1000 ? stem + "-" + std::to_string(n) : nimbus::orch::ownName(stem, draw())) + end;
  return name;
}

}  // namespace nimbusd

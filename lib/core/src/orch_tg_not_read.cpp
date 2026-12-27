#include "nimbus/orch/tg_kinds.h"

#ifdef NIMBUS_TG_EVERY_KIND

#include <algorithm>

// What a person reads when the assistant can't read what they sent (lane E2-IN1). It stands apart from orch_tg_kinds.cpp,
// whose words a model reads: a person is told what helps, a model gets facts (AGENTS.md rule 9).
namespace nimbus::tg {

std::string notReadLine(Side side, const std::vector<Attachment::Kind>& kinds) {
  using Kind = Attachment::Kind;
  std::vector<Kind> each;
  for (const Kind k : kinds)
    if (std::find(each.begin(), each.end(), k) == each.end()) each.push_back(k);
  std::string what;
  for (size_t i = 0; i < each.size(); ++i)
    what += std::string(i == 0 ? "" : i + 1 == each.size() ? " or " : ", ") + kindRow(each[i]).a;
  const bool file = side == Side::Hosted && each.size() == 1 && each[0] == Kind::Document;
  return "The assistant can't read " + what + " here. Send what matters in it as text" +
         (file ? ", or add a text file under Files on the assistant's page." : ".");
}

}  // namespace nimbus::tg

#endif

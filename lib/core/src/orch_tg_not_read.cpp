#include "nimbus/orch/tg_kinds.h"

#ifdef NIMBUS_TG_EVERY_KIND

#include "nimbus/orch/file_aids.h"   // join

// What a person reads when the assistant can't read what they sent (lane E2-IN1). It stands apart from orch_tg_kinds.cpp,
// whose words a model reads: a person is told what helps, a model gets facts (AGENTS.md rule 9).
namespace nimbus::tg {

std::string notReadLine(Side side, const std::vector<Attachment::Kind>& kinds) {
  using Kind = Attachment::Kind;
  using orch::aids::detail::join;
  static_assert((size_t)Kind::Count <= 32);
  uint32_t left = 0;   // each kind once, in the order they came
  for (const Kind k : kinds) left |= 1u << (unsigned)k;
  const bool file = side == Side::Hosted && left == 1u << (unsigned)Kind::Document;
  std::string what;
  for (const Kind k : kinds) {
    if (!(left & (1u << (unsigned)k))) continue;
    left &= ~(1u << (unsigned)k);
    what += join({what.empty() ? "" : left ? ", " : " or ", kindRow(k).a});
  }
  return join({"The assistant can't read ", what, " here. Send what matters in it as text",
               file ? ", or add a text file under Files on the assistant's page." : "."});
}

}  // namespace nimbus::tg

#endif

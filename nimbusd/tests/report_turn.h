#pragma once
#include "engine2_host.h"

// One helper's result as a report turn of the host, as plain::deliverReports hands it over (lane E2-RPT2). `fate`: what the
// chat's binding made of it.
namespace ndtest {
inline agent::plain::Status reportTurn(nimbusd::Engine2Host& host, const std::string& chat, const std::string& tag, const std::string& text,
                                       agent::JobEngine::FreshResult::Fate* fate = nullptr) {
  std::vector<agent::JobEngine::FreshResult> results(1);
  results[0].tag = tag;
  results[0].text = text;
  const agent::plain::Status st = host.reportTurn(chat, results);
  if (fate) *fate = results[0].fate;
  return st;
}
}  // namespace ndtest

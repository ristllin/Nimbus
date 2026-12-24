#pragma once
// plain/no_answer.h - why one of the person's services gave nothing (lane E2-FBK1). A turn nobody answered is told in one
// message: the line of the service asked last (plain/deliver.h person_lines), then one sentence for each of his others,
// then what the turn had done. By the class and status of an answer and by the device's own state, never by a message's
// words; no service's own text is in it. The gate (plain/head_gate.h) and the engine share it.
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "nimbus/harness/plain/exchange.h"   // ExchangeErr
#include "nimbus/orch/billing_refusal.h"     // RefusalWords, refusalWhy
#include "nimbus/orch/provider_slots.h"      // findProviderSlot: the name a person reads

namespace agent {
namespace plain {

enum class NoAnswer : uint8_t {
  NotAsked = 0,   // nothing the device knows closes it: the turn did not come to it
  Late,           // the turn had waited kServicesWaitMs for the others
  Limit,          // the owner's monthly limit on this device
  DayCap,         // his spending cap for a day
  Paused,         // the owner paused it
  Refused,        // its key, credit or model: ServiceState::words
  Unreachable, NoTime, Fault, Busy, Broken, Rejected,   // what the exchange with it ended with
  TooLarge,       // the conversation is over what it takes at once
  NotShared,      // it may not see what a connected account gave the turn
};
struct ServiceState {
  std::string provider;
  NoAnswer why = NoAnswer::NotAsked;
  nimbus::orch::RefusalWords words = nimbus::orch::RefusalWords::Key;
};
// The last word on a service counts.
__attribute__((noinline)) inline void putService(std::vector<ServiceState>& all, const ServiceState& s) {
  for (ServiceState& a : all)
    if (a.provider == s.provider) return void(a = s);
  all.push_back(s);
}
using ServicesFn = std::function<void(std::vector<ServiceState>& out)>;
// After this much waiting for services that gave nothing, a turn starts no further one.
inline constexpr uint32_t kServicesWaitMs = 180000;

inline NoAnswer noAnswerOf(ExchangeErr e) {
  switch (e) {
    case ExchangeErr::Transport: return NoAnswer::Unreachable;
    case ExchangeErr::Timeout: return NoAnswer::NoTime;
    case ExchangeErr::Server: return NoAnswer::Fault;
    case ExchangeErr::RateLimited: return NoAnswer::Busy;
    case ExchangeErr::KeyRefused: return NoAnswer::Refused;
    case ExchangeErr::Cut:
    case ExchangeErr::Malformed: return NoAnswer::Broken;
    case ExchangeErr::ContextRefused: return NoAnswer::TooLarge;
    default: return NoAnswer::Rejected;
  }
}

// After the service's name.
__attribute__((noinline)) inline const char* noAnswerWords(const ServiceState& s) {
  switch (s.why) {
    case NoAnswer::NotAsked: break;
    case NoAnswer::Late: return "wasn't asked, because it had taken too long";
    case NoAnswer::Limit: return "is at the monthly limit you set";
    case NoAnswer::DayCap: return "is paused by today's spending cap";   // the words of orch_head_switch.cpp kDay
    case NoAnswer::Paused: return "is paused";
    case NoAnswer::Refused: return nimbus::orch::refusalWhy(s.words);
    case NoAnswer::Unreachable: return "couldn't be reached";
    case NoAnswer::NoTime: return "gave no answer in time";
    case NoAnswer::Fault: return "has a problem right now";
    case NoAnswer::Busy: return "is busy right now";
    case NoAnswer::Broken: return "sent an answer that broke off";
    case NoAnswer::Rejected: return "refused the request";
    case NoAnswer::TooLarge: return "can't take a conversation this long";
    case NoAnswer::NotShared: return "may not see your connected accounts";
  }
  return "wasn't asked";
}

// "\nNo other service answered. Anthropic is at the monthly limit you set. Mistral gave no answer in time."; "" when he
// has no other than `asked`, the one the line before names ("": it names none, so that one is said too).
__attribute__((noinline)) inline std::string noOtherAnswered(const std::vector<ServiceState>& all, const std::string& asked) {
  std::string s;
  if (all.size() == 1) return s;
  for (const ServiceState& v : all) {
    if (v.provider == asked) continue;
    const nimbus::orch::ProviderSlot* slot = nimbus::orch::findProviderSlot(v.provider.c_str());
    s += !s.empty() ? " " : asked.empty() ? "\nNo service answered. " : "\nNo other service answered. ";
    s += slot ? slot->label : v.provider.c_str();
    s += " ";
    s += noAnswerWords(v);
    s += ".";
  }
  return s;
}

// What the turn had done before it failed (plain/truth.h doneLine counts it from the stored calls).
struct Done {
  std::vector<std::string> files;   // each once, by the name the call wrote
  uint32_t gone = 0;                // bit i: files[i] was deleted last
  unsigned unnamed = 0;             // changed files with no name of their own
  unsigned sent = 0, notes = 0, routines = 0, settings = 0, others = 0;
};
inline constexpr size_t kDoneFiles = 3;   // files named; the rest are counted
// "\nAlready done: budget/week47.csv changed, 2 messages sent."; "" when nothing was.
__attribute__((noinline)) inline std::string doneWords(const Done& d) {
  struct Count {
    size_t n;
    const char *one, *many;
  };
  std::string s;
  const char* before = "\nAlready done: ";
  size_t changed = d.unnamed, deleted = 0;   // past those named
  for (size_t i = 0; i < d.files.size(); ++i) {
    const bool gone = i < 32 && (d.gone >> i & 1);
    if (i >= kDoneFiles) {
      ++(gone ? deleted : changed);
      continue;
    }
    s += before;
    s += d.files[i];
    s += gone ? " deleted" : " changed";
    before = ", ";
  }
  const bool more = !s.empty();
  const Count counts[] = {{changed, more ? "1 more file changed" : "a file changed", more ? " more files changed" : " files changed"},
                          {deleted, "1 more file deleted", " more files deleted"},
                          {d.sent, "a message sent", " messages sent"},
                          {d.notes, "a note changed", " notes changed"},
                          {d.routines, "a reminder or routine changed", " reminders or routines changed"},
                          {d.settings, "a setting changed", " settings changed"},
                          {d.others, "something else started or changed", " other things started or changed"}};
  for (const Count& c : counts) {
    if (!c.n) continue;
    s += before;
    if (c.n > 1) s += std::to_string(c.n);
    s += c.n > 1 ? c.many : c.one;
    before = ", ";
  }
  return s.empty() ? s : s + ".";
}

}  // namespace plain
}  // namespace agent

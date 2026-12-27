#pragma once
#include <cctype>
#include <cstdint>
#include <cstring>
#include <string>

#include "nimbus/orch/provider_park.h"   // ParkKind, ParkCause: the one cause decision
#include "nimbus/orch/provider_slots.h"   // findProviderSlot: a slug said as its display name
#include "nimbus/orch/router_refusals.h"   // a router refusal is decided by its reason
#include "nimbus/orch/place_text.h"   // placed (E2-FIX650, 52)

// billing_refusal - ONE table for "the provider refused because the account is out
// of credit or quota", shared by every paid seam (the chat head's Billing step
// error, embeddings, the caption step, spawns, speech, the download scan) through
// the one provider park, so a new provider token is added once for all of them.
//
// A billing refusal is permanent until the owner adds credit or changes the key:
// retrying it on the same host costs a request every time and can never succeed.
// Lumi on 13-14 Oct: every turn sent an OpenAI 429 "no credits", a retry, an
// Anthropic 400 "credit balance is too low", a retry, then answered on Mistral.
//
// Recorded shapes (status, then the text or code that names billing):
//   - Anthropic: 400 invalid_request_error "Your credit balance is too low to
//     access the Anthropic API. Please go to Plans & Billing ...";
//   - OpenAI: 429 code "insufficient_quota" ("You exceeded your current quota,
//     please check your plan and billing details.") and the newer message
//     "You have no credits remaining. Add credits to continue ...";
//   - OpenAI embeddings: 429 code "credit_balance_exhausted";
//   - Mistral: 402 Payment Required.
// A provider's every 402 is billing whatever its body says. The Cumulo router is the
// exception: it names a reason, and the reason decides (router_refusals.h). Only
// insufficient_credits, credits_or_subscription_required and budget_exceeded are about
// this account's money. The clamp (insufficient_credits_for_call) refuses one call on a
// funded wallet; funding_cap_reached and ceiling_reached are the platform's own limits.
namespace nimbus {
namespace orch {

// A provider's own text and code markers, matched case-insensitively anywhere in the
// provider's error message or code. Exposed so a test can walk every token. The router's
// reasons are not here: its table decides them first (router_refusals.h).
inline constexpr const char* kBillingTokens[] = {
    "credit balance is too low",
    "insufficient_quota",
    "exceeded your current quota",
    "no credits remaining",
    "credit_balance_exhausted",
    "billing_hard_limit_reached",
};

namespace detail {
inline bool containsNoCase(const std::string& hay, const char* needle) {
  const size_t n = std::strlen(needle);
  if (n == 0 || hay.size() < n) return false;
  for (size_t i = 0; i + n <= hay.size(); i++) {
    size_t k = 0;
    while (k < n && std::tolower((unsigned char)hay[i + k]) == std::tolower((unsigned char)needle[k]))
      ++k;
    if (k == n) return true;
  }
  return false;
}
}  // namespace detail

// True when (status, text) is a billing refusal. `text` is anything the provider
// said: its error message, error code or type, or the device's whole error line
// ("resp HTTP 429: You have no credits remaining..."). status 0 = unknown.
inline bool isBillingRefusal(int status, const std::string& text) {
  const RouterAnswer router = readRouterAnswer(text);
  if (router.row) return router.action() == RouterAction::ParkBilling;
  if (!router.reason.empty()) return false;   // a reason this image does not know: per call
  if (status == 402) return true;
  if (status != 0 && status != 400 && status != 403 && status != 429) return false;
  for (const char* t : kBillingTokens)
    if (detail::containsNoCase(text, t)) return true;
  return false;
}

// One owner notice per billing episode per provider, shared by every seam that
// meets the refusal (chat turns, embeddings, the caption step, spawns, speech, the
// download scan): the first seam to see it sends the notice, the rest stay quiet
// until the episode ends (a request at that provider succeeds again, or its key
// changes). The latch lives in the one provider park (provider_park.h), which keeps
// it on flash, so a restart no longer re-sends the notice. It is the provider's one
// notice latch, whatever parked it: the chat head takes the same latch for a refused
// key (refusalTurnAnswer, the engine's held switch notices).
// True exactly once per episode: the caller that gets true sends the notice.
bool billingNoticeDue(const char* provider);
// The one cause decision for every line that explains a refused key, credit, limit, model or account (the owner's copy
// pass of 15 Dec 2026, lane E2-COPYA): the exchange's line, the stand-in notice, the head gate's notice and short
// answers, the voice card, the screen strip and card, the helper-start line and the health rows (parkWords), the
// photo and memory notices (billingNotice), the head-pause note and the /budget reply. Never by a message's words:
// "out of credit" only where the account is known empty, by HTTP 402 or the router's typed reason (ParkCause); any
// other billing class is the neutral Limit; a routed park by its cause; a refused model (the account check refused
// too, known while the device runs) is Model; an auth park at 403 with no cause is KeyOrModel (a refused key and a
// refused model both park there, and the model-only mark does not outlive a restart); any other auth park is Key.
enum class RefusalWords : uint8_t {
  Key,
  Credit,
  Limit,
  Model,
  RouterCredit,
  RouterPlan,
  RouterLimit,
  RouterHold,
  RouterClamp,
  KeyOrModel
};
__attribute__((noinline)) inline RefusalWords refusalWordsFor(ParkKind kind, ParkCause cause, int httpStatus, bool modelOnly) {
  switch (cause) {
    case ParkCause::WalletEmpty: return RefusalWords::RouterCredit;
    case ParkCause::NeedsPlan: return RefusalWords::RouterPlan;
    case ParkCause::KeyBudget: return RefusalWords::RouterLimit;
    case ParkCause::Suspended: return RefusalWords::RouterHold;
    case ParkCause::Unspecified: break;
  }
  if (modelOnly) return RefusalWords::Model;
  if (kind == ParkKind::Billing) return httpStatus == 402 ? RefusalWords::Credit : RefusalWords::Limit;
  return httpStatus == 403 ? RefusalWords::KeyOrModel : RefusalWords::Key;
}
// The decision's short forms, after the service's name (out of line: one copy of each table in the image): the screen strip's few words, the card's and the notices'
// phrase, and its one next step (the chat's longer lines are plain/deliver.h refusalClauseWords).
__attribute__((noinline)) inline const char* refusalStrip(RefusalWords w) {
  switch (w) {
    case RefusalWords::Credit:
    case RefusalWords::RouterCredit: return "is out of credit";
    case RefusalWords::Limit: return "refuses the account";
    case RefusalWords::Model: return "refuses a model";
    case RefusalWords::KeyOrModel: return "refuses a key or model";
    case RefusalWords::RouterPlan: return "needs a plan";
    case RefusalWords::RouterLimit: return "budget used up";
    case RefusalWords::RouterHold: return "account on hold";
    case RefusalWords::RouterClamp: return "credit too low";
    case RefusalWords::Key: break;
  }
  return "key refused";
}
__attribute__((noinline)) inline const char* refusalWhy(RefusalWords w) {
  switch (w) {
    case RefusalWords::Credit:
    case RefusalWords::RouterCredit: return "is out of credit";
    case RefusalWords::Limit: return "is refusing this account, usually for its credit or a limit set on it";
    case RefusalWords::Model: return placed("refuses the AI model picked on this device, or this account");
    case RefusalWords::KeyOrModel: return "is refusing this access key or the AI model picked for it";
    case RefusalWords::RouterPlan: return "needs credits or a plan for this account";
    case RefusalWords::RouterLimit: return placed("reached this device's monthly budget");
    case RefusalWords::RouterHold: return "says this account is on hold";
    case RefusalWords::RouterClamp: return "has too little credit for this request";
    case RefusalWords::Key: break;
  }
  return "refused the key";
}
__attribute__((noinline)) inline const char* refusalFix(RefusalWords w) {
  switch (w) {
    case RefusalWords::Credit: return "Add credit on their website";
    case RefusalWords::Limit: return "Check the account on their website";
    case RefusalWords::Model: return placed("Pick another model on the device's web page under Assistant > Models");
    case RefusalWords::KeyOrModel: return placed("Check both on the device's web page under Assistant > Models");
    case RefusalWords::RouterCredit:
    case RefusalWords::RouterPlan:
    case RefusalWords::RouterClamp: return parkCauseFix(ParkCause::WalletEmpty);
    case RefusalWords::RouterLimit: return parkCauseFix(ParkCause::KeyBudget);
    case RefusalWords::RouterHold: return parkCauseFix(ParkCause::Suspended);
    case RefusalWords::Key: break;
  }
  return "Update the key under Assistant > Models";
}

// The episode is over: the next refusal at this provider notices again.
void billingEpisodeEnd(const char* provider);

// The short answer to the owner's next message once a billing episode was told
// (provider_park.h refusalTurnAnswer): no next step again (the notice said it), only that the message went
// unanswered and that replies start again by themselves (the owner's copy pass of 15 Dec 2026, lane E2-COPYA: the
// wait is not said, and no cause is claimed: every billing park takes this line).
// `provider` is the service as a person reads it ("the AI service (Anthropic)" or a display name).
inline std::string billingShortAnswer(const std::string& provider, uint32_t recheckInMs) {
  (void)recheckInMs;   // E2-COPYA: neutral for every billing cause (a limit, a plan, a hold, an empty account)
  return "Not answered: " + provider + " is still refusing requests for this account. Replies start again by "
         "themselves once it accepts them.";
}

// The owner-facing words for a parked refusal (billing or key), plain and with the one next step, by the one cause
// decision (the owner's copy pass, E2-COPYA): `provider` a slug or a display name; `kind`, `cause` and `status` the
// park's; `next` the provider the turn moves to ("" = none). The support reference is not added here, as callers go on
// with a sentence of their own after it. Engine 1's hold notices, the photo and the memory seams.
inline std::string refusalNotice(const std::string& provider, ParkKind kind, ParkCause cause, int status,
                                 const std::string& next) {
  const RefusalWords w = refusalWordsFor(kind, cause, status, false);
  const ProviderSlot* slot = findProviderSlot(provider.c_str());
  std::string s = std::string(slot ? slot->label : provider.c_str()) + " " + refusalWhy(w) + ". " + refusalFix(w);
  if (!next.empty()) {
    const ProviderSlot* to = findProviderSlot(next.c_str());
    s += "; until then, a backup (" + std::string(to ? to->label : next.c_str()) + ") answers";
  }
  return s + ".";
}

}  // namespace orch
}  // namespace nimbus

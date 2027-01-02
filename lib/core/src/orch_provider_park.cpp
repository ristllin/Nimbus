#include "nimbus/orch/provider_park.h"

#include "nimbus/orch/provider_caps.h"   // spendStop, dayStopParkWords (E2-SPD1)

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

#include "nimbus/orch/billing_refusal.h"   // isBillingRefusal - the one billing table
#include "nimbus/orch/place_text.h"   // placed (E2-FIX650, 52)

namespace nimbus {
namespace orch {

namespace {
constexpr uint8_t kAllSeams = (uint8_t)((1u << kPaidSeamCount) - 1u);

uint8_t seamBit(PaidSeam s) { return (uint8_t)(1u << (uint8_t)s); }

bool laterOrEqual(uint32_t now, uint32_t at) { return (int32_t)(now - at) >= 0; }   // wrap-safe

// A provider name the record and the file can carry: 1-15 of [a-z0-9_-], or "*".
bool validName(const char* p) {
  if (!p || !*p) return false;
  const size_t n = std::strlen(p);
  if (n >= sizeof(ParkEntry::provider)) return false;
  for (size_t i = 0; i < n; i++) {
    const char c = p[i];
    const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
    if (!ok) return false;
  }
  return true;
}

std::string minutesText(uint32_t ms) {
  const uint32_t min = (ms + 59999u) / 60000u;
  if (min <= 1) return "in a minute";
  return "in " + std::to_string(min) + " minutes";
}
}  // namespace

const char* paidSeamSlug(PaidSeam s) {
  switch (s) {
    case PaidSeam::Chat:       return "chat";
    case PaidSeam::Spawn:      return "spawn";
    case PaidSeam::Embeddings: return "embeddings";
    case PaidSeam::Vision:     return "vision";
    case PaidSeam::Stt:        return "stt";
    case PaidSeam::Tts:        return "tts";
    case PaidSeam::UrlFetch:   return "url_fetch";
    case PaidSeam::ImageGen:   return "image_gen";
  }
  return "?";
}

const char* parkKindSlug(ParkKind k) {
  switch (k) {
    case ParkKind::None:    return "none";
    case ParkKind::Billing: return "billing";
    case ParkKind::Auth:    return "auth";
  }
  return "?";
}

namespace {
ParkKind kindOfAction(RouterAction a) {
  if (a == RouterAction::ParkBilling) return ParkKind::Billing;
  if (a == RouterAction::ParkAuth) return ParkKind::Auth;
  return ParkKind::None;
}
}  // namespace

ParkKind parkKindFor(int httpStatus, const std::string& text) {
  const RouterAnswer router = readRouterAnswer(text);
  if (router.row) return kindOfAction(router.action());
  if (isBillingRefusal(httpStatus, text)) return ParkKind::Billing;
  if (httpStatus == 401 || httpStatus == 403) return ParkKind::Auth;
  return ParkKind::None;
}

ParkKind parkKindForProvider(const char* provider, int httpStatus, const std::string& text) {
  if (!provider || std::strcmp(provider, "cumulo") != 0) return parkKindFor(httpStatus, text);
  const RouterAnswer router = readRouterAnswer(text);
  if (router.row) return kindOfAction(router.action());
  return router.reason.empty() && httpStatus == 401 ? ParkKind::Auth : ParkKind::None;
}

ParkCause parkCauseFor(const std::string& text) {
  const RouterAnswer a = readRouterAnswer(text);
  if (a.reason == "insufficient_credits") return ParkCause::WalletEmpty;
  if (a.reason == "credits_or_subscription_required") return ParkCause::NeedsPlan;
  if (a.reason == "budget_exceeded") return ParkCause::KeyBudget;
  if (a.reason == "account_suspended") return ParkCause::Suspended;
  return ParkCause::Unspecified;
}

const char* parkCauseWhy(ParkCause c) {
  switch (c) {
    case ParkCause::WalletEmpty: return " says the credit balance is empty";
    case ParkCause::NeedsPlan:   return " needs credits or a plan for this account";
    case ParkCause::KeyBudget:   return placed(" says this device reached its monthly limit");
    case ParkCause::Suspended:   return " says this account is suspended";
    case ParkCause::Unspecified: break;
  }
  return "";
}

const char* parkCauseFix(ParkCause c) {
  switch (c) {
    case ParkCause::WalletEmpty:
    case ParkCause::NeedsPlan:   return placed("Add credits on the Cumulo website");
    case ParkCause::KeyBudget:   return placed("Raise the limit on the Cumulo website");
    case ParkCause::Suspended:   return "Contact Cumulo support through the Cumulo website";
    case ParkCause::Unspecified: break;
  }
  return "";
}

// The park's reason after the service's display name, by the one cause decision (billing_refusal.h refusalWordsFor;
// the owner's copy pass, E2-COPYA): no HTTP status (a person's line carries it in its support reference). Said in chat
// when a helper cannot start, on the page's health rows and as a held head's why.
std::string parkWords(const char* provider, const ParkVerdict& v) {
  if (v.open) return std::string();
  const ProviderSlot* slot = provider ? findProviderSlot(provider) : nullptr;
  const std::string p = slot ? slot->label : provider && *provider ? provider : "the AI service";
#if NIMBUS_SPEND_FIGURES
  if ((v.paused & kPauseSpendCeiling) && spendStop() == SpendStop::Day) return dayStopParkWords(p);   // E2-SPD1
#endif
  if (v.paused & kPauseSpendCeiling) return "paid requests to " + p + " are paused: the monthly spend limit is reached";
  if (v.paused & kPauseProviderLimit) return "paid requests to " + p + " are paused: its monthly limit is reached";
  if (v.paused) return "paid requests to " + p + " are paused";
  return p + " " + refusalWhy(refusalWordsFor(v.kind, v.cause, v.httpStatus, false)) + "; it is checked again " +
         minutesText(v.recheckInMs);
}

// The voice refusal's words (src/agent/adapters/audio_stt.cpp), under the "Voice unavailable" title on the screen's
// two short lines (at most 48 characters): the service by its display name, never the slug, and the one next step
// (the owner's copy pass of 15 Dec 2026, lane E2-COPYA; the screen has no room for the support reference).
std::string parkShortWords(const char* provider, const ParkVerdict& v) {
  if (v.open) return std::string();
  const ProviderSlot* slot = provider ? findProviderSlot(provider) : nullptr;
  const std::string p = slot ? slot->label : provider && *provider ? provider : "The AI service";
  if (v.paused & (kPauseSpendCeiling | kPauseProviderLimit)) return "Spending limit reached. Raise it in Usage.";
  if (v.paused) return p + " is paused. Resume it in Usage.";
  if (v.cause == ParkCause::WalletEmpty) return p + " credit ran out. Add credit.";
  if (v.cause == ParkCause::NeedsPlan) return p + " needs credit or a plan.";
  if (v.cause == ParkCause::KeyBudget) return "Your " + p + " limit is reached.";
  if (v.cause == ParkCause::Suspended) return "Your " + p + " account is on hold.";
  // The one cause decision (billing_refusal.h refusalWordsFor): "out of credit" only at HTTP 402.
  switch (refusalWordsFor(v.kind, v.cause, v.httpStatus, false)) {
    case RefusalWords::Credit: return p + " is out of credit. Add credit.";
    case RefusalWords::Limit: return p + " refuses this account. Check it.";
    case RefusalWords::KeyOrModel: return p + " refuses a key or model. Check both.";
    default: break;
  }
  // At most 48 B with the longest name ("Cumulo Nimbus"): the third read's table found the old words at 52.
  return p + " refused the key. Check it.";
}

// A 403 park with no cause (a refused key or a refused model: the one cause decision's KeyOrModel).
std::string keyOrModelShortAnswer(const std::string& provider) {
  const char* why = refusalWhy(RefusalWords::KeyOrModel);   // "is refusing ...": the short answer says "still"
  return "Not answered: " + provider + " is still" + (why + 2) + ". " + refusalFix(RefusalWords::KeyOrModel) + ".";
}

// `provider`: the service as a person reads it ("the AI service (Anthropic)" or a display name).
std::string keyShortAnswer(const std::string& provider) {
  return "Not answered: the access key for " + provider +
         placed(" still needs replacing on the device's web page under AI.");
}

uint32_t parkKeyFingerprint(const std::string& key) {
  if (key.empty()) return 0;
  uint32_t h = 2166136261u;
  for (unsigned char c : key) {
    h ^= c;
    h *= 16777619u;
  }
  return h ? h : 1u;   // 0 means "unknown"
}

// ---- ProviderPark -------------------------------------------------------------

void ProviderPark::setStorage(ParkStorage s) {
  std::lock_guard<std::recursive_mutex> lk(mx_);
  storage_ = std::move(s);
  loaded_ = false;
}

uint32_t ProviderPark::epochNow() const { return storage_.epochS ? storage_.epochS() : 0u; }

uint32_t ProviderPark::clockNow() {
  if (storage_.nowMs) lastNowMs_ = storage_.nowMs();
  return lastNowMs_;
}

void ProviderPark::setLog(LogSink sink) {
  std::lock_guard<std::recursive_mutex> lk(mx_);
  log_ = sink;
}

void ProviderPark::noteOutcome(const Rec& r, const std::string& what) {
  if (!log_) return;
  pendingLog_ += std::string("park: ") + r.provider + " re-check " + what + "\n";
}

void ProviderPark::setRecordMemory(RecordAlloc alloc) {
  std::lock_guard<std::recursive_mutex> lk(mx_);
  recordAlloc_ = alloc;
}

ProviderPark::Span ProviderPark::recs() {
  if (!recs_) {
    const size_t bytes = sizeof(Rec) * kMaxProviders;
    void* p = recordAlloc_ ? recordAlloc_(bytes) : nullptr;
    if (!p) p = std::malloc(bytes);
    if (!p) std::abort();   // a few hundred bytes at the first question: as fatal as a failed static
    recs_ = static_cast<Rec*>(p);
    for (size_t i = 0; i < kMaxProviders; i++) new (&recs_[i]) Rec();
  }
  return Span{recs_, recs_ + kMaxProviders};
}

ProviderPark::Span ProviderPark::recs() const {
  return recs_ ? Span{recs_, recs_ + kMaxProviders} : Span{nullptr, nullptr};
}

ProviderPark::Rec* ProviderPark::find(const char* provider) {
  for (Rec& r : recs())
    if (r.provider[0] && std::strcmp(r.provider, provider) == 0) return &r;
  return nullptr;
}

const ProviderPark::Rec* ProviderPark::find(const char* provider) const {
  for (const Rec& r : recs())
    if (r.provider[0] && std::strcmp(r.provider, provider) == 0) return &r;
  return nullptr;
}

// The record for `provider`, created if new. A full table reuses a record with no
// park and no pause (a stale latch is the cheapest thing to lose), else the first.
ProviderPark::Rec* ProviderPark::ensure(const char* provider) {
  if (Rec* r = find(provider)) return r;
  const Span all = recs();
  Rec* slot = nullptr;
  for (Rec& r : all)
    if (!r.provider[0]) { slot = &r; break; }
  if (!slot)
    for (Rec& r : all)
      if (r.kind == ParkKind::None && !r.paused) { slot = &r; break; }
  if (!slot) slot = &all[0];
  *slot = Rec();
  std::snprintf(slot->provider, sizeof(slot->provider), "%s", provider);
  return slot;
}

void ProviderPark::dropIfEmpty(Rec& r) {
  if (r.kind == ParkKind::None && !r.noticed && !r.answered && !r.warnedDay && !r.paused) r = Rec();
}

void ProviderPark::endEpisode(Rec& r) {
  r.kind = ParkKind::None;
  r.httpStatus = 0;
  r.seamMask = 0;
  r.recheckAtMs = 0;
  r.sinceEpoch = 0;
  r.probing = false;
  r.noticed = false;
  r.answered = false;
  r.cause = ParkCause::Unspecified;
}

void ProviderPark::loadLocked(uint32_t nowMs) {
  lastNowMs_ = nowMs;
  if (loaded_ || !storage_.load) return;
  std::string blob;
  const int rc = storage_.load(blob);
  if (rc < 0) return;   // storage not ready yet: the next call tries again
  loaded_ = true;
  if (rc > 0) deserialize(blob, nowMs);
}

void ProviderPark::saveLocked() { dirty_ = true; }

void ProviderPark::flush() {
  std::lock_guard<std::mutex> io(saveMx_);
  std::function<bool(const std::string&)> save;
  std::string blob;
  std::string lines;
  LogSink sink = nullptr;
  {
    std::lock_guard<std::recursive_mutex> lk(mx_);
    lines.swap(pendingLog_);
    sink = log_;
    if (dirty_ && storage_.save) {
      dirty_ = false;
      save = storage_.save;
      blob = serialize(lastNowMs_);
    }
  }
  if (sink) {
    for (size_t at = 0; at < lines.size();) {
      const size_t eol = lines.find('\n', at);
      sink(lines.substr(at, eol - at).c_str());
      at = eol + 1;
    }
  }
  if (save) save(blob);
}

void ProviderPark::parkLocked(Rec& r, PaidSeam seam, ParkKind kind, int httpStatus, uint32_t nowMs,
                              ParkCause cause) {
  const bool wasRecheck = r.kind != ParkKind::None && (r.probing || laterOrEqual(nowMs, r.recheckAtMs));
  // A billing refusal and a refused key (401) hold for every seam; a 403 names one
  // model or endpoint the key may not use, so it closes only the seam that met it. The
  // router's account_suspended is a 403 about the whole account.
  const bool everySeam = kind == ParkKind::Billing || httpStatus != 403 || cause == ParkCause::Suspended;
  if (r.kind == ParkKind::None) r.sinceEpoch = epochNow();
  // The first refusal of a kind names it; a billing park is never downgraded.
  const bool upgrade = r.kind == ParkKind::None || (kind == ParkKind::Billing && r.kind != ParkKind::Billing);
  if (upgrade) {
    r.kind = kind;
    r.httpStatus = httpStatus;
  }
  // The latest thing the router said names it: a wallet that went from empty to a spent
  // key budget reads as the budget. A typed park with no words of its own keeps them.
  if (cause != ParkCause::Unspecified) r.cause = cause;
  r.seamMask |= everySeam ? kAllSeams : seamBit(seam);
  r.recheckAtMs = nowMs + kRecheckMs;
  r.probing = false;
  if (wasRecheck)
    noteOutcome(r, std::string("refused again (") + parkKindSlug(kind) + ", HTTP " + std::to_string(httpStatus) +
                       ") - next in 30 minutes");
}

ParkVerdict ProviderPark::available(const char* provider, PaidSeam seam, uint32_t keyFp, uint32_t nowMs) {
  FlushOnExit flushAfter{*this};   // after the lock below is released
  std::lock_guard<std::recursive_mutex> lk(mx_);
  return askLocked(provider, seam, keyFp, nowMs, /*claim=*/true);
}

ParkVerdict ProviderPark::peek(const char* provider, PaidSeam seam, uint32_t keyFp, uint32_t nowMs) {
  FlushOnExit flushAfter{*this};   // after the lock below is released
  std::lock_guard<std::recursive_mutex> lk(mx_);
  return askLocked(provider, seam, keyFp, nowMs, /*claim=*/false);
}

ParkVerdict ProviderPark::askLocked(const char* provider, PaidSeam seam, uint32_t keyFp, uint32_t nowMs, bool claim) {
  ParkVerdict v;
  if (!validName(provider)) return v;
  loadLocked(nowMs);
  Rec* r = find(provider);
  v.paused = (uint8_t)(pausedAll_ | (r ? r->paused : 0));
  if (v.paused) {
    v.open = false;
    return v;
  }
  if (!r || r->kind == ParkKind::None) return v;
  if (keyFp && r->keyFp && keyFp != r->keyFp) {   // a new key: a new start
    endEpisode(*r);
    r->keyFp = keyFp;
    dropIfEmpty(*r);
    saveLocked();
    v.keyChanged = true;
    return v;
  }
  if (!(r->seamMask & seamBit(seam))) return v;
  if (r->probing) {
    if (!laterOrEqual(nowMs, r->probeUntilMs)) return v;   // inside the probe's lease
    r->probing = false;                                    // no answer in the lease: a failed probe
    r->recheckAtMs = nowMs + kRecheckMs;
    noteOutcome(*r, "got no answer in time - next in 30 minutes");
    saveLocked();
  }
  if (laterOrEqual(nowMs, r->recheckAtMs)) {
    if (claim) {
      r->probing = true;   // one request goes; its answer re-parks, re-arms or ends it
      r->probeUntilMs = nowMs + kProbeLeaseMs;
      v.probe = true;
    } else {
      v.due = true;
    }
    return v;
  }
  v.open = false;
  v.kind = r->kind;
  v.httpStatus = r->httpStatus;
  v.cause = r->cause;
  v.recheckInMs = r->recheckAtMs - nowMs;
  return v;
}

bool ProviderPark::claimProbe(const char* provider, PaidSeam seam, uint32_t nowMs) {
  if (!validName(provider)) return false;
  FlushOnExit flushAfter{*this};   // after the lock below is released
  std::lock_guard<std::recursive_mutex> lk(mx_);
  loadLocked(nowMs);
  Rec* r = find(provider);
  if (!r || r->kind == ParkKind::None || r->probing || !(r->seamMask & seamBit(seam))) return false;
  if (!laterOrEqual(nowMs, r->recheckAtMs)) return false;
  r->probing = true;
  r->probeUntilMs = nowMs + kProbeLeaseMs;
  return true;
}

void ProviderPark::releaseProbe(const char* provider) {
  if (!validName(provider)) return;
  FlushOnExit flushAfter{*this};   // after the lock below is released
  std::lock_guard<std::recursive_mutex> lk(mx_);
  Rec* r = find(provider);
  if (!r || !r->probing) return;
  r->probing = false;
  noteOutcome(*r, "handed back - no request went out");
}

void ProviderPark::park(const char* provider, PaidSeam seam, uint32_t keyFp, ParkKind kind, int httpStatus,
                        uint32_t nowMs) {
  park(provider, seam, keyFp, Refusal{kind, httpStatus, ParkCause::Unspecified}, nowMs);
}

void ProviderPark::park(const char* provider, PaidSeam seam, uint32_t keyFp, const Refusal& refusal, uint32_t nowMs) {
  if (refusal.kind == ParkKind::None || !validName(provider)) return;
  FlushOnExit flushAfter{*this};   // after the lock below is released
  std::lock_guard<std::recursive_mutex> lk(mx_);
  loadLocked(nowMs);
  Rec* r = ensure(provider);
  if (keyFp && r->keyFp && keyFp != r->keyFp) endEpisode(*r);   // the old key's park is over
  if (keyFp) r->keyFp = keyFp;
  parkLocked(*r, seam, refusal.kind, refusal.httpStatus, nowMs, refusal.cause);
  saveLocked();
}

ParkKind ProviderPark::noteAnswer(const char* provider, PaidSeam seam, uint32_t keyFp, int httpStatus,
                                  const std::string& text, uint32_t nowMs) {
  if (httpStatus >= 200 && httpStatus < 300) {
    noteSuccess(provider, seam);
    return ParkKind::None;
  }
  const ParkKind kind = parkKindForProvider(provider, httpStatus, text);
  if (kind == ParkKind::None) {
    if (answerEndsPark(provider, text))
      noteSuccess(provider, seam);   // this call was refused; the account is fine
    else
      noteFailure(provider, nowMs);
    return kind;
  }
  park(provider, seam, keyFp, Refusal{kind, httpStatus, parkCauseFor(text)}, nowMs);
  return kind;
}

bool ProviderPark::noteSuccess(const char* provider, PaidSeam seam) {
  if (!validName(provider)) return false;
  FlushOnExit flushAfter{*this};   // after the lock below is released
  std::lock_guard<std::recursive_mutex> lk(mx_);
  loadLocked(clockNow());
  Rec* r = find(provider);
  if (!r || (r->kind == ParkKind::None && !r->noticed)) return false;
  if (r->kind != ParkKind::None && !(r->seamMask & seamBit(seam))) return false;
  if (r->kind != ParkKind::None) noteOutcome(*r, "answered - open again");
  endEpisode(*r);
  dropIfEmpty(*r);
  saveLocked();
  return true;
}

void ProviderPark::noteFailure(const char* provider, uint32_t nowMs) {
  if (!validName(provider)) return;
  FlushOnExit flushAfter{*this};   // after the lock below is released
  std::lock_guard<std::recursive_mutex> lk(mx_);
  loadLocked(nowMs);
  Rec* r = find(provider);
  if (!r || r->kind == ParkKind::None) return;
  if (!r->probing && !laterOrEqual(nowMs, r->recheckAtMs)) return;
  r->probing = false;
  r->recheckAtMs = nowMs + kRecheckMs;
  noteOutcome(*r, "failed without a verdict - next in 30 minutes");
  saveLocked();
}

void ProviderPark::pause(const char* provider, uint8_t causes) {
  if (!causes || !provider) return;
  std::lock_guard<std::recursive_mutex> lk(mx_);
  if (std::strcmp(provider, kPauseAllProviders) == 0) {
    pausedAll_ |= causes;
    return;
  }
  if (!validName(provider)) return;
  ensure(provider)->paused |= causes;
}

void ProviderPark::resume(const char* provider, uint8_t causes) {
  if (!causes || !provider) return;
  FlushOnExit flushAfter{*this};   // after the lock below is released (a cleared latch is saved)
  std::lock_guard<std::recursive_mutex> lk(mx_);
  if (std::strcmp(provider, kPauseAllProviders) == 0) {
    pausedAll_ &= (uint8_t)~causes;
    return;
  }
  if (!validName(provider)) return;
  loadLocked(clockNow());
  Rec* r = find(provider);
  if (!r) return;
  r->paused &= (uint8_t)~causes;
  // E2-CFIX3: a lifted dollar-limit pause with no refusal parked leaves no latch behind, so a later billing or
  // key park is told. (A latch another seam took with nothing parked stays: that seam told the episode.)
  if ((causes & kPauseProviderLimit) && r->kind == ParkKind::None && !r->paused) {
    if (r->noticed || r->answered) saveLocked();
    r->noticed = false;
    r->answered = false;
  }
  dropIfEmpty(*r);
}

uint8_t ProviderPark::pausedBy(const char* provider) const {
  std::lock_guard<std::recursive_mutex> lk(mx_);
  const Rec* r = validName(provider) ? find(provider) : nullptr;
  return (uint8_t)(pausedAll_ | (r ? r->paused : 0));
}

bool ProviderPark::noticeDue(const char* provider) {
  if (!validName(provider)) return true;   // an unnamed provider cannot be latched: tell
  FlushOnExit flushAfter{*this};   // after the lock below is released
  std::lock_guard<std::recursive_mutex> lk(mx_);
  loadLocked(clockNow());
  Rec* r = ensure(provider);
  if (r->noticed) return false;
  r->noticed = true;
  saveLocked();
  return true;
}

void ProviderPark::episodeEnd(const char* provider) {
  if (!validName(provider)) return;
  FlushOnExit flushAfter{*this};   // after the lock below is released
  std::lock_guard<std::recursive_mutex> lk(mx_);
  loadLocked(clockNow());
  Rec* r = find(provider);
  if (!r || (!r->noticed && !r->answered)) return;
  r->noticed = false;
  r->answered = false;
  dropIfEmpty(*r);
  saveLocked();
}

bool ProviderPark::shortAnswerDue(const char* provider) {
  if (!validName(provider)) return false;   // an unnamed provider cannot be latched: say nothing more
  FlushOnExit flushAfter{*this};   // after the lock below is released
  std::lock_guard<std::recursive_mutex> lk(mx_);
  loadLocked(clockNow());
  Rec* r = ensure(provider);
  if (r->answered) return false;
  r->answered = true;
  r->noticed = true;   // the short answer follows the notice: never the other way round
  saveLocked();
  return true;
}

bool ProviderPark::isParked(const char* provider) {
  if (!validName(provider)) return false;
  std::lock_guard<std::recursive_mutex> lk(mx_);
  loadLocked(clockNow());
  const Rec* r = find(provider);
  return r && r->kind != ParkKind::None;
}

bool ProviderPark::keyRefused(const char* provider, uint32_t keyFp) {
  if (!validName(provider)) return false;
  std::lock_guard<std::recursive_mutex> lk(mx_);
  loadLocked(clockNow());
  const Rec* r = find(provider);
  if (!r || r->kind != ParkKind::Auth || r->seamMask != kAllSeams) return false;
  return !keyFp || !r->keyFp || keyFp == r->keyFp;
}

void ProviderPark::keyWorks(const char* provider, uint32_t keyFp) {
  if (keyRefused(provider, keyFp)) noteSuccess(provider, PaidSeam::Chat);   // which writes the file, so under no lock here
}

bool ProviderPark::isProbing(const char* provider) {
  if (!validName(provider)) return false;
  std::lock_guard<std::recursive_mutex> lk(mx_);
  const Rec* r = find(provider);
  return r && r->kind != ParkKind::None && r->probing;
}

ParkCause ProviderPark::causeOf(const char* provider) {
  if (!validName(provider)) return ParkCause::Unspecified;
  std::lock_guard<std::recursive_mutex> lk(mx_);
  loadLocked(clockNow());
  const Rec* r = find(provider);
  return r && r->kind != ParkKind::None ? r->cause : ParkCause::Unspecified;
}

bool ProviderPark::answerEndsPark(const char* provider, const std::string& text) {
  if (!provider || std::strcmp(provider, "cumulo") != 0) return false;
  return routerAnswerProvesAccount(readRouterAnswer(text), causeOf(provider) == ParkCause::KeyBudget);
}

uint32_t ProviderPark::recheckInMs(const char* provider) {
  if (!validName(provider)) return 0;
  std::lock_guard<std::recursive_mutex> lk(mx_);
  const uint32_t now = clockNow();
  loadLocked(now);
  const Rec* r = find(provider);
  if (!r || r->kind == ParkKind::None || r->probing || laterOrEqual(now, r->recheckAtMs)) return 0;
  return r->recheckAtMs - now;
}

bool ProviderPark::dailyWarningDue(const char* provider, uint32_t dayKey) {
  if (!validName(provider) || !dayKey) return false;
  FlushOnExit flushAfter{*this};   // after the lock below is released
  std::lock_guard<std::recursive_mutex> lk(mx_);
  loadLocked(clockNow());
  Rec* r = ensure(provider);
  if (r->warnedDay == dayKey) return false;
  r->warnedDay = dayKey;
  saveLocked();
  return true;
}

bool ProviderPark::warnedOn(const char* provider, uint32_t dayKey) {
  if (!validName(provider) || !dayKey) return false;
  std::lock_guard<std::recursive_mutex> lk(mx_);
  loadLocked(clockNow());
  const Rec* r = find(provider);
  return r && r->warnedDay == dayKey;
}

size_t ProviderPark::snapshot(ParkEntry* out, size_t cap, uint32_t nowMs) {
  std::lock_guard<std::recursive_mutex> lk(mx_);
  loadLocked(nowMs);
  size_t n = 0;
  for (const Rec& r : recs()) {
    if (!r.provider[0] || n >= cap) continue;
    ParkEntry& e = out[n++];
    e = ParkEntry();
    std::memcpy(e.provider, r.provider, sizeof(e.provider));
    e.kind = r.kind;
    e.httpStatus = r.httpStatus;
    e.seamMask = r.seamMask;
    e.recheckInMs = r.kind != ParkKind::None && !laterOrEqual(nowMs, r.recheckAtMs) ? r.recheckAtMs - nowMs : 0;
    e.sinceEpoch = r.sinceEpoch;
    e.probing = r.probing;
    e.noticed = r.noticed;
    e.answered = r.answered;
    e.warnedDay = r.warnedDay;
    e.paused = (uint8_t)(r.paused | pausedAll_);
    e.cause = r.cause;
  }
  return n;
}

// "PK1\n" then one line per record with durable state:
//   <provider> <kind> <status> <seamMask> <recheckInS> <recheckEpoch> <sinceEpoch> <noticed> <warnedDay> <keyFp hex> <cause>
// recheckEpoch is the wall-clock re-check time when the clock is known (0 = not);
// recheckInS is the relative wait, used when either clock is unknown at load.
// <noticed> is 0 (not told), 1 (told) or 2 (told, and the one short answer to a
// refused turn went out): an older image reads any non-zero value as "told". <cause> (a
// ParkCause, only when the router named one) came later: an older image stops reading
// before it, and a line without it reads as Unspecified.
namespace {
unsigned noticedCode(bool answered, bool noticed) { return answered ? 2u : (noticed ? 1u : 0u); }
void appendCause(char* line, size_t cap, int len, ParkCause cause) {
  if (cause == ParkCause::Unspecified || len <= 0 || (size_t)len >= cap) return;
  std::snprintf(line + len, cap - (size_t)len, " %u", (unsigned)cause);
}
}  // namespace

std::string ProviderPark::serialize(uint32_t nowMs) const {
  std::lock_guard<std::recursive_mutex> lk(mx_);
  std::string out = "PK1\n";
  const uint32_t epoch = epochNow();
  for (const Rec& r : recs()) {
    if (!r.provider[0] || (r.kind == ParkKind::None && !r.noticed && !r.answered && !r.warnedDay)) continue;
    uint32_t inS = 0;
    if (r.kind != ParkKind::None && !r.probing && !laterOrEqual(nowMs, r.recheckAtMs))
      inS = (r.recheckAtMs - nowMs + 999u) / 1000u;
    char line[128];
    const int len = std::snprintf(line, sizeof(line), "%s %u %d %u %lu %lu %lu %u %lu %08lx", r.provider,
                                  (unsigned)r.kind, r.httpStatus, (unsigned)r.seamMask, (unsigned long)inS,
                                  (unsigned long)(epoch && inS ? epoch + inS : 0u), (unsigned long)r.sinceEpoch,
                                  noticedCode(r.answered, r.noticed), (unsigned long)r.warnedDay,
                                  (unsigned long)r.keyFp);
    appendCause(line, sizeof(line), len, r.cause);
    out += line;
    out += '\n';
  }
  return out;
}

namespace {
// One saved line: <provider> <kind> <status> <seamMask> <recheckInS> <recheckEpoch>
// <sinceEpoch> <noticed> <warnedDay> <keyFp hex> [<cause>]. False for anything else.
struct SavedRec {
  char prov[16] = {};
  unsigned kind = 0, mask = 0, noticed = 0, cause = 0;
  int status = 0;
  unsigned long inS = 0, recheckEpoch = 0, since = 0, warned = 0, fp = 0;
};
bool parseSaved(const std::string& line, SavedRec& out) {
  const int got = std::sscanf(line.c_str(), "%15s %u %d %u %lu %lu %lu %u %lu %lx %u", out.prov, &out.kind, &out.status,
                              &out.mask, &out.inS, &out.recheckEpoch, &out.since, &out.noticed, &out.warned, &out.fp,
                              &out.cause);
  if (out.cause > (unsigned)ParkCause::Suspended) out.cause = 0;   // a newer image's: its words are not known here
  return got >= 10 && validName(out.prov) && out.kind <= (unsigned)ParkKind::Auth;
}
// What is left of a saved wait after a restart: the wall clock decides when both the
// save and now know it; otherwise the saved wait is used whole (never shorter than the
// truth). Never more than one whole re-check wait.
uint32_t leftAfterRestart(const SavedRec& r, uint32_t epoch) {
  uint32_t leftS = (uint32_t)r.inS;
  if (epoch && r.recheckEpoch) leftS = r.recheckEpoch > epoch ? (uint32_t)(r.recheckEpoch - epoch) : 0u;
  return leftS > ProviderPark::kRecheckMs / 1000u ? ProviderPark::kRecheckMs / 1000u : leftS;
}
}  // namespace

bool ProviderPark::deserialize(const std::string& blob, uint32_t nowMs) {
  std::lock_guard<std::recursive_mutex> lk(mx_);
  if (blob.rfind("PK1\n", 0) != 0) return false;
  const Span all = recs();
  Rec keep[kMaxProviders];   // pauses are RAM only: kept across the load
  for (size_t i = 0; i < kMaxProviders; i++) {
    keep[i] = all[i];
    all[i] = Rec();
  }
  const uint32_t epoch = epochNow();
  bool clean = true;
  size_t at = 4, n = 0;
  while (at < blob.size() && n < kMaxProviders) {
    const size_t eol = blob.find('\n', at);
    const std::string line = blob.substr(at, eol == std::string::npos ? std::string::npos : eol - at);
    at = eol == std::string::npos ? blob.size() : eol + 1;
    SavedRec sr;
    if (!parseSaved(line, sr)) {
      clean = false;
      continue;
    }
    Rec& r = all[n++];
    std::snprintf(r.provider, sizeof(r.provider), "%s", sr.prov);
    r.kind = (ParkKind)sr.kind;
    r.httpStatus = sr.status;
    r.seamMask = (uint8_t)(sr.mask & kAllSeams);
    r.recheckAtMs = nowMs + leftAfterRestart(sr, epoch) * 1000u;
    r.sinceEpoch = (uint32_t)sr.since;
    r.noticed = sr.noticed != 0;
    r.answered = sr.noticed >= 2;
    r.warnedDay = (uint32_t)sr.warned;
    r.keyFp = (uint32_t)sr.fp;
    r.cause = (ParkCause)sr.cause;
  }
  for (const Rec& k : keep)
    if (k.paused && k.provider[0]) ensure(k.provider)->paused |= k.paused;
  return clean;
}

void ProviderPark::clear() {
  std::lock_guard<std::recursive_mutex> lk(mx_);
  for (Rec& r : recs()) r = Rec();
  pausedAll_ = 0;
}

void ProviderPark::forgetParks(uint32_t nowMs) {
  FlushOnExit flushAfter{*this};   // after the lock below is released
  std::lock_guard<std::recursive_mutex> lk(mx_);
  loadLocked(nowMs);
  for (Rec& r : recs()) {
    if (!r.provider[0]) continue;
    Rec kept;
    std::memcpy(kept.provider, r.provider, sizeof(kept.provider));
    kept.paused = r.paused;
    r = kept;
    dropIfEmpty(r);
  }
  saveLocked();
}

void ProviderPark::forgetStorage() {
  std::lock_guard<std::recursive_mutex> lk(mx_);
  storage_ = ParkStorage();
  loaded_ = false;
  lastNowMs_ = 0;
}

ProviderPark& providerPark() {
  static ProviderPark p;
  return p;
}

ProviderPick pickOpenProvider(const std::vector<std::string>& order,
                              const std::function<std::string(const std::string&)>& keyOf, PaidSeam seam,
                              uint32_t nowMs) {
  ProviderPick pick;
  for (const std::string& p : order) {
    const std::string key = keyOf ? keyOf(p) : std::string();
    if (key.empty()) continue;
    const ParkVerdict v = providerPark().available(p.c_str(), seam, parkKeyFingerprint(key), nowMs);
    if (v.open) {
      pick.provider = p;
      return pick;
    }
    if (pick.closedWhy.empty()) pick.closedWhy = parkWords(p.c_str(), v);
  }
  return pick;
}

bool billingNoticeDue(const char* provider) { return providerPark().noticeDue(provider); }
void billingEpisodeEnd(const char* provider) { providerPark().episodeEnd(provider); }

RefusalTurnAnswer refusalTurnAnswer(const char* provider, bool ownerWrote) {
  if (providerPark().noticeDue(provider)) return RefusalTurnAnswer::Notice;
  if (ownerWrote && providerPark().shortAnswerDue(provider)) return RefusalTurnAnswer::Short;
  return RefusalTurnAnswer::Nothing;
}

}  // namespace orch
}  // namespace nimbus

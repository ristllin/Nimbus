// Guards scaled to the head, the spend of one request, identical-call suppression
// (plain/guards.h). Lane RB-E1b; the soft guards, the loop and the table at full lane RB-X3.
#include "nimbus/harness/plain/guards.h"

#include <ArduinoJson.h>

#include <algorithm>
#include <memory>
#include <vector>

#include "nimbus/harness/plain/exchange.h"
#include "nimbus/harness/plain/texts.h"
#include "nimbus/orch/model_price_defaults.h"   // kDefaultCacheShare: a hand-built cost's cache share
#include "nimbus/orch/price_lookup.h"   // headRatesFor: the one price lookup (E2-PRC1)
#include "nimbus/orch/tool_groups.h"
#include "nimbus/orch/usage_ledger.h"   // costMicro: tokens x rate, saturating
#include "nimbus/orch/tx/budget.h"
#include "nimbus/orch/tx/item.h"

namespace agent {
namespace plain {

namespace {

uint32_t clamp32(uint64_t v) { return v > UINT32_MAX ? UINT32_MAX : (uint32_t)v; }

// Tokens x (micro-USD per 1M tokens), floored, saturating (the ledger's costMicro: an owner's provider
// price reaches 4.29e13 per 1M, and a plain product wrapped u64 into a cheap figure; re-check 3).
uint64_t costOf(uint64_t tokens, uint64_t microPerM) { return nimbus::orch::costMicro(tokens, microPerM); }
uint64_t addSat(uint64_t a, uint64_t b) { return UINT64_MAX - a < b ? UINT64_MAX : a + b; }
// A hand-built cost's default cache share of the input rate, saturating.
uint64_t shareOf(uint64_t in, uint32_t permille) { return costOf(in, (uint64_t)permille * 1000); }

}  // namespace

Status guardLimitsFor(int storedRounds, const HeadCost& cost, GuardLimits& out) {
  return guardLimitsFor(storedRounds, cost, false, out);
}

namespace {

// The size and spend caps for a turn of `rounds` requests: a progressing turn of that
// many requests at the head's size fits, so only a runaway (requests far above the due mark,
// every round a cache miss) reaches them.
void capsFor(const HeadCost& cost, uint16_t rounds, GuardLimits& out) {
  const uint64_t request = cost.requestTokensAtTrigger ? cost.requestTokensAtTrigger : kDefaultRequestTokens;
  out.maxPromptTokens = clamp32(std::max<uint64_t>(4ull * cost.targetTokens, (uint64_t)rounds * request));
  out.maxSpendMicroUsd = turnSpendCapMicro(cost, rounds);
}

uint32_t fnv(uint32_t h, const std::string& s) {
  for (unsigned char ch : s) h = (h ^ ch) * 16777619u;
  return h;
}
uint32_t keyHash(const std::string& a, const std::string& b) {
  return fnv(fnv(2166136261u, a) ^ 0x9e3779b9u, b) | 1u;   // never 0
}

// An error as the loop rule compares it: its first line, at most kErrorKeyBytes, without digits, so
// a request id, a timestamp or a counter in the text does not make the same failure look new.
constexpr size_t kErrorKeyBytes = 160;
uint32_t errorKey(const std::string& text) {
  std::string k;
  for (size_t i = 0; i < text.size() && text[i] != '\n' && k.size() < kErrorKeyBytes; ++i)
    if (text[i] < '0' || text[i] > '9') k += text[i];
  return keyHash(k, "");
}

// What one turn remembers is bounded: past it a new call or text is progress, unremembered.
constexpr size_t kProgressMemory = 512;

}  // namespace

uint32_t turnSpendCapMicro(const HeadCost& cost, uint16_t rounds) {
  const uint64_t today =
      std::max<uint64_t>(kMinSpendCapMicroUsd, (uint64_t)rounds * cost.warmRequestMicroUsd + cost.coldRequestMicroUsd);
  if (!cost.monthCeilingMicroUsd) return clamp32(today);
  const uint64_t share = cost.monthCeilingMicroUsd / 100 * kTurnSpendCeilingPercent;
  return clamp32(std::max<uint64_t>(kMinSpendCapMicroUsd, std::min(today, share)));
}

Status guardLimitsFor(int storedRounds, const HeadCost& cost, bool attended, GuardLimits& out) {
  out = GuardLimits{};
  // A stored orchLoopRnds of 8 or less reads as 16 (the old engine's default was 8); 9 to 32 is
  // honoured; above 32 is the ceiling.
  out.rounds = storedRounds <= 8 ? kDefaultRounds : (uint16_t)std::min<int>(storedRounds, kMaxRounds);
  out.softWallMs = kSoftWallMs;
  out.attended = attended;
  // Unattended: today's limits (ruling 84 item 9). Attended: the soft figures are checked again
  // and the hard ones bound the turn (ruling 84 item 2).
  out.hardRounds = attended ? std::max<uint16_t>(kHardRounds, out.rounds) : out.rounds;
  out.timeLimitMs = attended ? kAttendedHardWallMs - kLastRoundReserveMs : kSoftWallMs;
  out.lastRoundWallMs = attended ? kAttendedHardWallMs : kHardWallMs;
  capsFor(cost, attended ? out.hardRounds : kDefaultRounds, out);   // unattended: today's 16 x
  return Status::success();
}

HeadCost guardCostFor(const nimbus::orch::tx::HeadBudget& budget, const HeadRates& rates, ColdWrite cold) {
  HeadCost c;
  c.targetTokens = budget.tokens.aim;
  c.requestTokensAtTrigger = budget.tokens.due;
  c.inMicroPerM = rates.in;
  c.outMicroPerM = rates.out;
  c.cacheReadMicroPerM = rates.cacheRead;
  c.cacheWriteMicroPerM = rates.cacheWrite;
  c.cacheWrite1hMicroPerM = rates.cacheWrite1h;
  c.longOver = rates.longOver;
  c.longInMicroPerM = rates.longIn;
  c.longOutMicroPerM = rates.longOut;
  c.longCacheReadMicroPerM = rates.longCacheRead;
  c.longCacheWriteMicroPerM = rates.longCacheWrite;
  c.longCacheWrite1hMicroPerM = rates.longCacheWrite1h;
  const uint32_t p = budget.tokens.due;
  c.warmRequestMicroUsd = requestMicroUsd(c, RequestTokens{p / 10, kGuardOutputTokens, p - p / 10, 0});
  // A cold request on a wire with cache points writes its whole prompt to the cache (lane E2-PRC1): at
  // the write price of the lifetime the request marks, never at the plain input price (25 % low at 5
  // minutes, 100 % at 1 hour). Elsewhere it is plain input, as before.
  c.coldRequestMicroUsd =
      cold == ColdWrite::None
          ? requestMicroUsd(c, RequestTokens{p, kGuardOutputTokens, 0, 0})
          : requestMicroUsd(c, RequestTokens{0, kGuardOutputTokens, 0, p, cold == ColdWrite::OneHour ? p : 0});
  return c;
}

// A call progresses unless suppression answered it or it failed exactly as its previous attempt.
void GuardProgress::noteCall(const std::string& tool, const std::string& args, bool suppressed, bool isError,
                             const std::string& result) {
  if (suppressed) return;
  const uint32_t key = keyHash(tool, args);
  const uint32_t outcome = isError ? errorKey(result) : 0;
  for (std::pair<uint32_t, uint32_t>& a : attempts) {
    if (a.first != key) continue;
    const bool same = outcome && a.second == outcome;
    a.second = outcome;
    if (same) return;
    roundProgressed = progressed = true;
    return;
  }
  if (attempts.size() < kProgressMemory) attempts.emplace_back(key, outcome);
  roundProgressed = progressed = true;
}

void GuardProgress::noteVerdict(bool progress) {
  if (progress) roundProgressed = this->progressed = true;
}

void GuardProgress::noteText(const std::string& text) {
  if (text.empty()) return;
  const uint32_t h = keyHash(text, "");
  if (std::find(texts.begin(), texts.end(), h) != texts.end()) return;
  if (texts.size() < kProgressMemory) texts.push_back(h);
  progressed = true;
}

void GuardProgress::endRound() {
  idle = roundProgressed ? 0 : (uint8_t)std::min<int>(idle + 1, 255);
  roundProgressed = false;
}

SoftCheck checkSoftGuards(const GuardLimits& limits, const GuardState& state, GuardProgress& progress,
                          GuardTrip& which) {
  which = GuardTrip::None;
  if (!limits.attended || !limits.rounds || !limits.softWallMs) return SoftCheck::None;
  const uint16_t atRounds = progress.nextRounds ? progress.nextRounds : limits.rounds;
  const uint32_t atMs = progress.nextMs ? progress.nextMs : limits.softWallMs;
  const bool byRounds = state.rounds >= atRounds;
  const bool byTime = (uint64_t)state.elapsedMs + kMinRequestMs >= atMs;
  if (!byRounds && !byTime) return SoftCheck::None;
  which = byRounds ? GuardTrip::Rounds : GuardTrip::Time;
  if (!progress.progressed) return SoftCheck::Stop;
  progress.progressed = false;   // the next check asks for progress since this one
  // The next check is the next multiple of the interval past where the turn is now, so one long
  // round never makes the next boundary due at once.
  if (byRounds) progress.nextRounds = (uint16_t)std::min<uint32_t>((state.rounds / limits.rounds + 1u) * limits.rounds, UINT16_MAX);
  if (byTime) {
    const uint64_t now = (uint64_t)state.elapsedMs + kMinRequestMs;
    progress.nextMs = (uint32_t)std::min<uint64_t>((now / limits.softWallMs + 1) * limits.softWallMs, UINT32_MAX);
  }
  return SoftCheck::GoOn;
}

Status checkGuards(const GuardLimits& limits, const GuardState& state, GuardTrip& out) {
  out = GuardTrip::None;
  if (!limits.rounds || !limits.softWallMs || !limits.hardRounds || !limits.timeLimitMs)
    return Status::fail(Err::InvalidArgument, "plain::checkGuards");
  if (state.idleRounds >= kLoopRounds) out = GuardTrip::Loop;
  else if (state.rounds >= limits.hardRounds) out = GuardTrip::Rounds;
  else if ((uint64_t)state.elapsedMs + kMinRequestMs >= limits.timeLimitMs) out = GuardTrip::Time;
  else if (limits.maxSpendMicroUsd && state.spendMicroUsd >= limits.maxSpendMicroUsd) out = GuardTrip::Spend;
  else if (limits.maxPromptTokens && state.promptTokens >= limits.maxPromptTokens) out = GuardTrip::Size;
  return Status::success();
}

uint32_t requestMicroUsd(const HeadCost& cost, const RequestTokens& t) {
  // A request over the long-prompt threshold is billed at the long tier, every term (E2-FIX6).
  const uint64_t whole = t.longest ? t.longest : (uint64_t)t.prompt + t.cacheRead + t.cacheWrite;
  const bool tier = cost.longOver && cost.longInMicroPerM && whole > cost.longOver;
  const uint64_t in = tier ? cost.longInMicroPerM : cost.inMicroPerM;
  const uint64_t out = tier ? cost.longOutMicroPerM : cost.outMicroPerM;
  const uint64_t readRate = tier ? cost.longCacheReadMicroPerM : cost.cacheReadMicroPerM;
  const uint64_t writeRate = tier ? cost.longCacheWriteMicroPerM : cost.cacheWriteMicroPerM;
  const uint64_t write1hRate = tier ? cost.longCacheWrite1hMicroPerM : cost.cacheWrite1hMicroPerM;
  // headRatesFor always fills the cache rates; a cost built by hand with none takes the default share.
  const nimbus::orch::CacheShare& sh = nimbus::orch::kDefaultCacheShare;
  const uint64_t cacheR = readRate ? readRate : shareOf(in, sh.readPermille);
  const uint64_t cacheW = writeRate ? writeRate : shareOf(in, sh.write5mPermille);
  const uint64_t cacheW1h = write1hRate ? write1hRate : shareOf(in, sh.write1hPermille);
  const uint32_t long1h = std::min(t.cacheWrite1h, t.cacheWrite);
  uint64_t sum = addSat(costOf(t.prompt, in), costOf(t.output, out));
  sum = addSat(sum, costOf(t.cacheRead, cacheR));
  sum = addSat(sum, costOf(t.cacheWrite - long1h, cacheW));
  sum = addSat(sum, costOf(long1h, cacheW1h));
  return clamp32(sum);
}

bool headRatesFor(const std::string& provider, const std::string& model, HeadRates& out) {
  out = HeadRates{};
  const nimbus::orch::PriceRow p = nimbus::orch::priceOf(provider, model);
  if (!p.rate.in || !p.rate.out) return false;
  out.in = p.rate.in;
  out.out = p.rate.out;
  out.cacheRead = p.rate.cacheR;
  out.cacheWrite = p.rate.cacheW;
  out.cacheWrite1h = p.rate.cacheW1h;
  if (!p.longOver || !p.longRate.in || !p.longRate.out) return true;
  out.longOver = p.longOver;
  out.longIn = p.longRate.in;
  out.longOut = p.longRate.out;
  out.longCacheRead = p.longRate.cacheR;
  out.longCacheWrite = p.longRate.cacheW;
  out.longCacheWrite1h = p.longRate.cacheW1h;
  return true;
}

Status isPureTool(const std::string& name, bool& out) {
  out = !name.empty() && nimbus::orch::toolClassFor(name).effect == nimbus::orch::EffectClass::Pure;
  return name.empty() ? Status::fail(Err::InvalidArgument, "plain::isPureTool") : Status::success();
}

namespace {

// Identical-call suppression: what one chat's turn has read so far. A pure call whose target
// and arguments match an earlier call of the same turn, while that call's result is still shown
// whole and no effect has been tried since, is answered with a pointer to it instead of running.
struct Suppression {
  struct Seen {
    std::string key;    // the tool it reached, then its arguments as parsed and written again
    uint64_t q = 0;     // its stored result
    bool bulk = false;  // over tier 1: ladder rung 2 may stub it once it is older than the newest two rounds
  };
  // One turn's attempt: a retry of the turn (same number, next attempt, a fresh open) starts clean.
  std::string chat;
  uint32_t turn = 0;
  uint8_t attempt = 0;
  uint32_t startedMs = 0;
  std::vector<Seen> seen;
  const ToolCall* pending = nullptr;   // the pure call that was let run, until its result lands
  std::string pendingKey;

  static std::string keyOf(const ToolCall& c, const ArduinoJson::JsonDocument& doc, bool parsed) {
    std::string args;
    if (!parsed) args = c.argsJson;
    else serializeJson(doc, args);
    return c.name + '\n' + args;
  }

  // Arguments that name a span measured back from now (since_hours, before_days, recent, ...): the same
  // call later in the turn may answer differently, so it is never answered from an earlier one.
  static bool relativeToNow(const ArduinoJson::JsonDocument& doc) {
    static const char* const kWords[] = {"since", "before", "after", "ago", "recent", "latest", "now",
                                         "minutes", "hours", "days", "today"};
    if (!doc.is<ArduinoJson::JsonObjectConst>()) return false;
    for (ArduinoJson::JsonPairConst kv : doc.as<ArduinoJson::JsonObjectConst>()) {
      const std::string k = kv.key().c_str();
      for (const char* w : kWords)
        if (k.find(w) != std::string::npos) return true;
    }
    return false;
  }

  void sync(const TurnCtx& t) {
    if (t.turn == turn && t.chatKey == chat && t.attempt == attempt && t.startedMs == startedMs) return;
    chat = t.chatKey;
    turn = t.turn;
    attempt = t.attempt;
    startedMs = t.startedMs;
    seen.clear();
    pending = nullptr;
  }

  DispatchDecision before(const DispatchCtx& ctx) {
    DispatchDecision d;
    pending = nullptr;
    if (!ctx.turn || !ctx.call) return d;
    sync(*ctx.turn);
    if (!ctx.pure) {   // a write, a poll, the clock, the web: the world may have moved, nothing earlier answers
      seen.clear();
      return d;
    }
    const ToolCall& target = ctx.target ? *ctx.target : *ctx.call;
    ArduinoJson::JsonDocument doc;
    const bool parsed = !deserializeJson(doc, target.argsJson, ArduinoJson::DeserializationOption::NestingLimit(64));
    if (parsed && relativeToNow(doc)) return d;
    std::string key = keyOf(target, doc, parsed);
    for (const Seen& s : seen)
      if (s.key == key && (!s.bulk || s.q > ctx.stubThrough)) {   // whole after this round's ladder step
        d.verdict = DispatchVerdict::Answer;
        d.text = texts::tool_results::kSameAsEarlier;
        return d;
      }
    pending = ctx.call;
    pendingKey = std::move(key);
    return d;
  }

  void after(const ResultCtx& ctx) {
    if (!pending || ctx.call != pending || !ctx.output) return;
    pending = nullptr;
    if (ctx.output->isError || ctx.output->outside) return;   // only a whole internal result answers a repeat
    seen.push_back(Seen{std::move(pendingKey), ctx.q, ctx.output->text.size() > nimbus::orch::tx::kTier1Receipt});
  }
};

}  // namespace

Status installSuppression(PlainHooks& hooks) {
  std::shared_ptr<Suppression> s = std::make_shared<Suppression>();
  Status st = hooks.beforeDispatch(HookSlot::Suppression, [s](const DispatchCtx& c) { return s->before(c); });
  if (!st.ok()) return st;
  return hooks.afterResult(HookSlot::Suppression, [s](const ResultCtx& c) { s->after(c); });
}

}  // namespace plain
}  // namespace agent

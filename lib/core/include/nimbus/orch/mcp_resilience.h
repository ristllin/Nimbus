#pragma once
#include <cstdint>
#include <vector>

#include "nimbus/orch/mcp_client.h"  // ErrorKind

// mcp_resilience - the PORTABLE resilience policy for the outbound MCP client
// (host-tested via pio test -e native): a per-server circuit breaker plus the
// retry-with-jitter and retryability rules. NO Arduino / time / RNG here - the
// device seam passes in the current millis() and a random jitter value, so the
// whole policy is deterministic under test.
//
// Why a breaker at all: the turn path is single-TLS-slot and fully serialized
// (AGENTS.md frozen invariant). A dead or slow MCP server would otherwise burn
// the turn's whole budget on every call, one timeout after another. The breaker
// trips after a few consecutive failures and then fails FAST (no socket, no
// wait) until a cooldown elapses, so one bad server cannot wedge a turn.
namespace nimbus {
namespace orch {
namespace mcp {

// ---- retryability ------------------------------------------------------------

// Whether a failed exchange is worth retrying. Transient transport faults
// (timeout, connect, 5xx, empty 2xx) are; a definitive answer (auth rejected,
// malformed body, an RPC error, an over-cap body) is not - retrying just wastes
// the budget. `httpStatus` is only consulted for ErrorKind::Http.
bool isRetryable(ErrorKind kind, int httpStatus);

// The server turned the request away at its door, by its HTTP status alone (sign-in, permission, address, rate): what was asked
// was not begun (E2-ASK2: a call the owner approved still waits then).
bool refusedUnread(int httpStatus);

// The session a request carried is unknown to the server, which was restarted since: 404 by the protocol, 400 from many. The
// request was not begun; a client opens a new session and asks once more.
bool sessionGone(int httpStatus, bool hadSession);

// ---- retry backoff -----------------------------------------------------------

struct RetryConfig {
  int      maxAttempts = 3;      // total tries incl. the first (>=1)
  uint32_t baseDelayMs = 250;    // first backoff window
  uint32_t capDelayMs  = 4000;   // per-attempt ceiling before jitter
};

// The delay before retry `attempt` (0-based: the wait AFTER attempt 0 fails).
// Equal-jitter backoff: window = min(cap, base << attempt); the delay is
// window/2 + (jitter mod (window/2 + 1)), i.e. uniformly in [window/2, window].
// `jitter` is any value the caller sourced (device: esp_random()).
uint32_t retryDelayMs(const RetryConfig& cfg, int attempt, uint32_t jitter);

// ---- circuit breaker ---------------------------------------------------------

enum class BreakerState : uint8_t { Closed = 0, Open = 1, HalfOpen = 2 };

struct BreakerConfig {
  int      failureThreshold = 3;      // consecutive failures in Closed -> Open
  uint32_t openCooldownMs   = 30000;  // Open dwell before a HalfOpen probe
};

// A per-server breaker. Not thread-safe by design (the turn path is serialized);
// one instance lives per configured MCP server in the device seam.
class CircuitBreaker {
 public:
  CircuitBreaker() = default;
  explicit CircuitBreaker(const BreakerConfig& cfg) : cfg_(cfg) {}

  // May a request proceed at `nowMs`? In Open, transitions to HalfOpen (allowing
  // ONE probe) once the cooldown has elapsed; otherwise returns false. In
  // HalfOpen a second concurrent call would also return true, but the path is
  // serialized so at most one probe is in flight.
  bool allow(uint32_t nowMs);

  // Report the outcome of the request that allow() cleared.
  void onSuccess();
  void onFailure(uint32_t nowMs);

  BreakerState state() const { return state_; }
  int consecutiveFailures() const { return consecutiveFailures_; }

  // ms until allow() would clear a probe (0 when it would clear now). Lets the
  // caller render "server <x> is cooling down, try again in Ns".
  uint32_t cooldownRemaining(uint32_t nowMs) const;

 private:
  BreakerConfig cfg_;
  BreakerState  state_ = BreakerState::Closed;
  int           consecutiveFailures_ = 0;
  uint32_t      openedAt_ = 0;
};

// ---- which server's tool list is read next (lane E2-ASK1, item 233) ----------

// One server of the owner's list, as the choice sees it. A message has room for one list.
struct ListAsk {
  bool     waits = false;   // its list is not read yet, and its breaker lets a request through
  uint32_t askedMs = 0;     // when it was last asked, 0: never since the device started
};

// The mark of one asked at `nowMs`: 0 says never, and a mark is never ahead of the clock (its age would be the clock's whole round).
constexpr uint32_t askedAt(uint32_t nowMs) { return nowMs ? nowMs : 1; }

// Which of them to ask on this message: one never asked before all others, in the order of the list, then the one asked longest ago;
// -1 for none. So a server that does not answer holds up each of the others for one message, not for as long as it stays away.
int nextListToAsk(const std::vector<ListAsk>& servers, uint32_t nowMs);

// A call names a tool of this server that is not here (a restart; plain/rails.h): may the list be read in that call, which waits
// for it? Once in 30 s, for what did not answer a moment ago would only hold the reply up again; when the owner presses a button
// for it, always.
constexpr bool listAskedInCall(const ListAsk& s, uint32_t nowMs, bool pressed) {
  return s.waits && (pressed || s.askedMs == 0 || nowMs - s.askedMs >= 30000u);
}

// Between messages the lists are read one every 5 s, as long as a server is left that was never asked (a start, a new server):
// the wait for Telegram ends when the next one is due (net/tg_poll_sched.h), instead of one list a wait. One that was asked and
// did not answer shortens no wait: messages and the calls themselves ask it again.
class ListPace {
 public:
  static constexpr uint32_t kEveryMs = 5000;
  bool due(uint32_t nowMs) const { return !looked_ || nowMs - at_ >= kEveryMs; }
  void looks(uint32_t nowMs) { at_ = nowMs, looked_ = true; }
  void found(bool one) { more_ = one; }   // none to ask: none is left
  uint32_t msToNext(uint32_t nowMs) const { return !more_ ? UINT32_MAX : due(nowMs) ? 0 : kEveryMs - (nowMs - at_); }

 private:
  uint32_t at_ = 0;
  bool looked_ = false, more_ = true;
};

}  // namespace mcp
}  // namespace orch
}  // namespace nimbus

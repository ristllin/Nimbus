// connector_watch.h - which of the owner's connectors a request leaves out for now, and why (lane E2-CON1).
//
// A provider refuses every request that carries a connector whose server it cannot use (board, 23 Dec 2026: HTTP 400 at each
// message, for one connector). So a refused request is asked once more without them, and what the provider does then says
// whether they were the cause: a status and a behavior, never the refusal's words. A refused request is not billed and the
// second one is the answer the turn needs anyway, so the search costs no paid request.
//
//   one was left out, and it was answered       that one is found: told to the owner once, tried again after kTryAgainMs
//   several were left out, and it was answered  each is tried again from the next turn on, one a turn
//   refused again                               another cause: they come back, and this turn asks no more (undo)
//   a tried one is answered                     it works: told only when the owner was told that it was gone
//
// A try is made only at a turn's first request: Claude binds its thinking to the tools it was made under, so a change inside a
// turn can be refused by itself. A connector that is switched off or removed is forgotten; one whose address or token changed is
// tried at the next turn, and told again when it is still dead. An OAuth sign-in made anew is not seen here (its token changes
// by itself): the next try finds it.
//
// One for the device, as its turns run one after the other. Plain data, so it costs no code at start. `load` and `save` keep it
// over a restart; the time of the last try is not kept (kTryAgainMs starts again).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "nimbus/orch/connectors_wire.h"

namespace agent {
namespace plain {

class ConnectorWatch {
 public:
  using Infos = std::vector<nimbus::orch::ConnectorInfo>;
  static constexpr uint32_t kTryAgainMs = 30u * 60u * 1000u;
  static constexpr size_t kMax = 24;   // as many as the connector stores hold

  // The host's small file (raw bytes): read once, at the first request that may carry a connector; written when it changes.
  std::string (*load)() = nullptr;
  bool (*save)(const std::string& bytes) = nullptr;

  // At each render of a request that may carry the owner's connectors: switches off in `cs` those left out for now and adds
  // their names to `text`. `first`: the turn's first request. True: it carries one of them.
  bool look(Infos& cs, const nimbus::orch::BearerFn& bearer, const char* head, bool first, uint32_t nowMs, std::string& text);
  // The request just rendered was refused: the one on trial is left out, else all it carried.
  void refused();
  // Refused without them too: what refused() left out comes back.
  void undo();
  // The request just rendered was answered.
  void answered(uint32_t nowMs);
  // Whether the owner is owed a line; that line ("": its connector is gone from `cs`); told() once the channel took it.
  bool owes();
  std::string line(const Infos& cs) const;
  void told();

 private:
  enum : uint8_t { kOut = 1, kDue = 2, kFound = 4, kTold = 8, kChanged = 16, kAsked = 32, kCarried = 64 };
  struct Entry {
    uint32_t id;           // the connector's name and provider
    uint32_t setUp : 24;   // its address and token; 0: not looked at yet
    uint32_t flags : 8;    // kAsked: left out of the resend whose verdict is open; kDue: tried at the next turn
  };
  void read(uint32_t nowMs);
  void match(const Infos& cs, const nimbus::orch::BearerFn& bearer);
  void store();

  Entry all_[kMax] = {};
  uint32_t tickMs_ = 0, stored_ = 0;
  uint8_t n_ = 0, at_ = 0;
  bool read_ = false;
};

extern ConnectorWatch connectorWatch;

// What the owner reads, with the name he gave the connector.
inline constexpr char kConnectorGone[] =
    "The connector \"%.64s\" can't be reached, so answers go on without it. It is tried again in about 30 minutes. Check it "
    "under Assistant > Connectors, or switch it off there.";
inline constexpr char kConnectorBack[] = "The connector \"%.64s\" works again.";

}  // namespace plain
}  // namespace agent

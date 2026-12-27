#pragma once
// old_chats.h - lane E2-MOV1: the owner's chats of an earlier release as the one conversation engine 2 has.
//
// The earlier releases kept the web chat and every admin's Telegram chat apart, each with its own /clear and its own
// summary; engine 2 has one conversation for the owner, whatever chat he writes in. The import and the search both read
// the earlier rows through here, so that a rule of one chat never decides about another chat's rows:
//   * a chat's /clear holds for that chat: its rows up to its own newest /clear come back empty (their ids stay, so the
//     reader pages on), and no chat's /clear row is handed on, or the search would stop there for every chat;
//   * the summary the import takes over is the web chat's: its rows up to the summary's last one are marked
//     (tx::kSummedTag), so that the import leaves them to the summary and still takes the Telegram rows beside them.
// A Telegram chat's own summary is not taken over: its rows are imported as they are, the newest first within the
// budget, and the older ones are named and found by search.
#include <sys/stat.h>

#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "nimbus/orch/compact.h"         // ChatFold
#include "nimbus/orch/episodic.h"        // EpisodicStore
#include "nimbus/orch/tx/old_engine.h"   // EpisodicRowSource, hasTag, rowIdNumber

#include "engine2_host.h"
#include "rig.h"

namespace nimbusd {

class OldOwnerChats {
 public:
  using Chats = std::function<std::vector<std::string>()>;    // the web chat and every admin's Telegram chat, now
  using Fold = std::function<nimbus::orch::ChatFold()>;       // the web chat's summary record
  OldOwnerChats(const nimbus::orch::EpisodicStore& store, std::string web, Chats chats, Fold webFold)
      : store_(store), web_(std::move(web)), chats_(std::move(chats)), webFold_(std::move(webFold)) {}

  std::vector<nimbus::orch::EpisodicMessage> query(const nimbus::orch::MsgQuery& q, nimbus::orch::EpiQueryInfo& info) {
    nimbus::orch::MsgQuery owner = q;
    owner.sessionId.clear();
    owner.sessionAllow = chats_();
    std::vector<nimbus::orch::EpisodicMessage> rows = store_.query(owner, &info);
    const uint64_t summed = nimbus::orch::tx::rowIdNumber(webFold_().thru);
    for (nimbus::orch::EpisodicMessage& m : rows) {
      if (nimbus::orch::tx::hasTag(m.tags, nimbus::orch::tx::kStoredTag)) continue;   // engine 2's own
      uint64_t cleared = 0;
      if (!lastClear(m.sessionId, cleared)) {   // not known is never "not cleared": the reader gets no row, and stops
        info.newerExists = info.cursorStale = true;
        return {};
      }
      const uint64_t id = nimbus::orch::tx::rowIdNumber(m.id);
      if (id <= cleared) blank(m);
      else if (m.sessionId == web_ && id <= summed) m.tags += std::string(m.tags.empty() ? "" : ",") + nimbus::orch::tx::kSummedTag;
    }
    return rows;
  }

 private:
  static void blank(nimbus::orch::EpisodicMessage& m) {
    m.role = "system";
    m.kind = nimbus::orch::MsgKind::Message;
    m.text.clear();
    m.tags.clear();
  }
  // The chat's newest /clear row an earlier release wrote (0: none). Read once: only an earlier release writes one, and
  // none runs beside this one. False when the store does not answer.
  bool lastClear(const std::string& chat, uint64_t& at) {
    const auto known = cleared_.find(chat);
    if (known != cleared_.end()) return at = known->second, true;
    nimbus::orch::tx::EpisodicRowSource src(chat, [this, &chat](const nimbus::orch::MsgQuery& q, nimbus::orch::EpiQueryInfo& info) {
      nimbus::orch::MsgQuery own = q;
      own.sessionId.clear();
      own.sessionAllow = {chat};
      return store_.query(own, &info);
    });
    uint64_t from = 0, clear = 0;
    std::vector<nimbus::orch::tx::DayRow> page;
    for (bool end = false; !end;) {
      if (!src.read(from, 0, kPage, page, end).ok()) return false;
      for (const nimbus::orch::tx::DayRow& r : page)
        if (r.clearBoundary) clear = r.id;
      if (page.empty()) break;
      from = page.back().id;
    }
    at = cleared_[chat] = clear;
    return true;
  }

  static constexpr size_t kPage = 256;
  const nimbus::orch::EpisodicStore& store_;
  std::string web_;
  Chats chats_;
  Fold webFold_;
  std::map<std::string, uint64_t> cleared_;
};

// The owner's earlier rows and the web chat's summary record of `rig`, for the import and for search.
inline void bindOldOwnerChats(NimbusdRig& rig, Engine2Options& o) {
  const auto owners = [&rig] {
    std::vector<std::string> chats = {kWebChatId};
    for (const auto& m : rig.telegramAccess().members())
      if (m.owner) chats.push_back(m.id);
    return chats;
  };
  o.oldFold = [&rig] { return rig.foldState(kWebChatId); };
  o.oldFoldByRow = true;
  const auto old = std::make_shared<OldOwnerChats>(rig.episodic(), kWebChatId, owners, o.oldFold);
  o.clearOld = [&rig, owners](const std::string& row) { rig.clearOldConversations(owners(), row); };
  o.oldRows = [old](const nimbus::orch::MsgQuery& q, nimbus::orch::EpiQueryInfo& info) { return old->query(q, info); };
}

// Ruling 692: an update gives nobody a smaller assistant without their choice. The older releases ran OpenAI's assistant on
// gpt-5.6 (b6f9802: gpt-5.5) while nobody chose a model; the table's default is a much smaller one. So the first start on
// an older volume stores it as the page does: the person sees it under Models and can change it. Once: afterwards engine 2
// has its own files there. The other providers' defaults are as large as before.
inline void keepAssistantModel(NimbusdRig& rig, const std::string& dataDir) {
  struct stat st;
  if (::stat((dataDir + "/mem/tx").c_str(), &st) == 0 || !rig.episodic().messageCount()) return;
  if (rig.hostBadge() != "openai" || rig.options().models.count("openai")) return;
  if (rig.applyOrchModel("openai", "gpt-5.6")) std::fprintf(stderr, "[nimbusd] move-in: the assistant stays on gpt-5.6\n");
}

}  // namespace nimbusd

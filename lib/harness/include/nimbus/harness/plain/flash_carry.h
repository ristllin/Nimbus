#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include "nimbus/harness/plain/chat_commands.h"   // readGeneration, freeGeneration, storeGeneration
#include "nimbus/orch/notes.h"                    // parseLine, formatLine - the member notes' merge
#include "nimbus/orch/tx/log.h"                   // TxFiles, kTxRoot

// plain/flash_carry.h - lane E2-Z15 item 12 (ruling 133 item 4): at the first boot where the card answers again,
// what the internal-flash tier kept meanwhile goes to the card, once, and nothing is dropped silently.
//   - The conversations: each chat's flash folders (<chat>, <chat>_c<n>), in number order, are copied file by
//     file to the card as that chat's next free conversation numbers after the card's own. E2-Z24 (ruling 133
//     item 4 as written): when the card has a conversation of its own (its current folder holds anything) it STAYS
//     the current one; only when the card has none does the newest flash conversation become current (its number
//     is stored before its flash copy leaves, E2-Z37). E2-Z37 (review item 4): the carried ones must be EARLIER
//     conversations search reaches, so the card's own current conversation then moves above them (copied, the
//     number moved, the old copy removed); its first conversation (number 0, which holds the earlier engine's rows)
//     cannot move: the carried ones stay above it, and search reaches them there too (E2-CARD1, plain_history.cpp).
//     E2-CARD1 (CUM-1037): a chat whose import is due (CarryImportDue) and that the card has no conversation of
//     keeps number 0 for the import, and its flash conversations go in above it, closed (carryConversations).
//     E2-SML3: a /clear made without the card is carried out on it. A chat whose flash number is above 0, and that has
//     nothing said in its current conversation on the card, gets the device's /clear row in the card's history before
//     anything moves (CarryAsk::cleared); what was said after that /clear goes on as above, and when nothing was, the
//     chat gets a fresh, empty number: neither the talk that /clear ended nor a message held before it comes back. A
//     conversation of the card's own that holds anything stays the current one all the same (ruling 133 item 4).
//     The copy stops at the first failure (a later folder never goes ahead of an earlier one), and a failed
//     copy's files on the card are removed again (no partial folder for search). A flash folder is removed only
//     once every file of it is on the card byte for byte; a chat whose card number cannot be read, or a copy that
//     fails, stays on flash (tried again at the next boot). E2-Z37 (review item 5): exactly once and restartable
//     at every step, by a marker on the card and a byte comparison (see readCarryMark).
//   - The members' notes: merged by key into the card's file (the flash copy is the newer, so its value wins;
//     a key only the card has is kept), the result written before the flash file is removed.
// Portable, host-tested (test_tx_card_files).
namespace agent {
namespace plain {

struct CarryReport {
  uint32_t conversations = 0;   // flash conversations now on the card
  uint32_t kept = 0;            // flash conversations left on flash (a read or a write failed)
  uint32_t current = 0;         // E2-Z24: chats whose newest flash conversation became current (the card had none)
  uint32_t stayed = 0;          // E2-Z37: chats whose own conversation on the card stayed current
  uint32_t unreached = 0;       // E2-Z37: of those, chats whose carried ones sit above the current one (E2-CARD1:
                                // search reaches them there; the log line names them)
  uint32_t cleared = 0;         // E2-SML3: chats whose /clear made without the card was carried out on it
  uint64_t bytes = 0;
};

// E2-Z37 (review item 6): the ending of the owner's line, from both counters.
enum class CarryEnding : uint8_t { None, Own, Newest, Each };
inline CarryEnding carryEnding(const CarryReport& r) {
  if (r.current && r.stayed) return CarryEnding::Each;
  if (r.current) return CarryEnding::Newest;
  return r.stayed ? CarryEnding::Own : CarryEnding::None;
}

// One file from `from` to `to` (4 KB slices), from byte `done` on (what an earlier, cut copy already wrote there);
// false on any short read or refused write, or when `to` does not end at the source's size.
inline bool carryFile(nimbus::orch::tx::TxFiles& from, nimbus::orch::tx::TxFiles& to, const std::string& src,
                      const std::string& dst, uint64_t& bytes, size_t done = 0) {
  size_t size = 0;
  if (!from.size(src, size) || done > size) return false;
  const size_t start = done;
  std::string buf(4096, '\0');
  if (size == 0 && !to.writeWhole(dst, std::string())) return false;
  while (done < size) {
    size_t got = 0;
    const size_t want = std::min(buf.size(), size - done);
    if (!from.readAt(src, done, &buf[0], want, got) || got != want || !to.append(dst, buf.data(), got)) return false;
    done += got;
  }
  size_t back = 0;
  if (!to.size(dst, back) || back != size) return false;
  bytes += size - start;
  return true;
}

// Every file of a chat folder and its b/ folder, as paths below `dir`.
inline bool folderFiles(nimbus::orch::tx::TxFiles& f, const std::string& dir, std::vector<std::string>& out) {
  std::vector<std::string> names, bulk;
  if (!f.list(dir, names) || !f.list(dir + "/b", bulk)) return false;
  for (const std::string& n : names) out.push_back(n);
  for (const std::string& n : bulk) out.push_back("b/" + n);
  return true;
}

// The conversation number of a folder name of `chat` (0: the bare first one); false: another chat's.
inline bool folderNumber(const std::string& chat, const std::string& folder, uint32_t& n) {
  n = 0;
  if (folder == chat) return true;
  const std::string pre = chat + "_c";
  if (folder.rfind(pre, 0) != 0 || folder.size() == pre.size() ||
      folder.find_first_not_of("0123456789", pre.size()) != std::string::npos)
    return false;
  n = (uint32_t)std::strtoul(folder.c_str() + pre.size(), nullptr, 10);
  return true;
}

// The chats named by `folders` (the flash tier's folder names under kTxRoot).
inline std::vector<std::string> carryChats(const std::vector<std::string>& folders) {
  std::vector<std::string> chats;
  for (const std::string& f : folders) {
    const size_t at = f.rfind("_c");
    std::string base = f;
    if (at != std::string::npos && at + 2 < f.size() && f.find_first_not_of("0123456789", at + 2) == std::string::npos)
      base = f.substr(0, at);
    if (std::find(chats.begin(), chats.end(), base) == chats.end()) chats.push_back(base);
  }
  return chats;
}

// The card folder of conversation `n` of `chat`.
inline std::string conversationDir(const std::string& chat, uint32_t n) {
  return std::string(nimbus::orch::tx::kTxRoot) + "/" + chat + (n ? "_c" + std::to_string(n) : "");
}

// The files of `dir` on `card` that a failed copy wrote: removed again, so no partial folder is left for search.
inline void uncarry(nimbus::orch::tx::TxFiles& card, const std::string& dir, const std::vector<std::string>& files) {
  for (const std::string& f : files) (void)card.remove(dir + "/" + f);
}

// The import's own file in a conversation's folder (tx::migratedPath), and its temp.
inline bool importMarker(const std::string& f) { return f == "migrated.json" || f == "migrated.json.tmp"; }
// The head: a cache, rebuilt from the segments.
inline bool carryCache(const std::string& f) { return f == "head.json" || f == "head.json.tmp"; }

// Has anything been said in the card's conversation `at` of `chat`: a file of it other than those two (E2-SML3)? One that
// cannot be read: as if it had.
inline bool cardConversationSays(nimbus::orch::tx::TxFiles& card, const std::string& chat, uint32_t at) {
  std::vector<std::string> files;
  if (!folderFiles(card, conversationDir(chat, at), files)) return true;
  return std::any_of(files.begin(), files.end(), [](const std::string& f) { return !importMarker(f) && !carryCache(f); });
}

// True when the card's current conversation of `chat` (number `at`) holds anything: the card's own state wins. Any file of
// number 0 counts: its marker says that the import ran there. A later number gets a marker at its /clear, before anything is
// said in it (E2-SML3): there only what was said does.
inline bool cardHasConversation(nimbus::orch::tx::TxFiles& card, const std::string& chat, uint32_t at) {
  if (at) return cardConversationSays(card, chat, at);
  std::vector<std::string> files;
  return !folderFiles(card, conversationDir(chat, at), files) || !files.empty();   // cannot tell: as if it has one
}

// The chats with a conversation number of their own on the internal flash (<chat>.gen): one cleared there with nothing said
// before or after it has no folder.
inline std::vector<std::string> numberedChats(nimbus::orch::tx::TxFiles& flash) {
  std::vector<std::string> names, chats;
  (void)flash.list(nimbus::orch::tx::kTxRoot, names);
  for (std::string n : names) {
    if (n.size() > 4 && n.compare(n.size() - 4, 4, ".tmp") == 0) n.resize(n.size() - 4);
    if (n.size() <= 4 || n.compare(n.size() - 4, 4, ".gen") != 0) continue;
    n.resize(n.size() - 4);
    if (std::find(chats.begin(), chats.end(), n) == chats.end()) chats.push_back(n);
  }
  return chats;
}

// ---- E2-Z37 (review item 5): exactly once, restartable at every step ------------------------------------------
// The carry knows a copy it made earlier by comparing bytes, pointed at by a marker on the card,
// /mem/tx/<chat>.carry: "f <n> <flash folder>" is written before a flash folder is copied to the card's number n,
// "m <to> <from>" before the card's own conversation is copied from number `from` to `to`. A cut leaves the marker,
// and the next boot looks at that number only: a copy that holds every source file from its first byte (the card's
// copy may have grown since) is whole and is not copied again; one whose every file is the start of its source is
// finished from where it stopped; anything else is not the carry's (a /clear took the number since): the marker is
// stale and a new number is taken. head.json is a cache (rebuilt from the segments; the pins kept in it go with the
// copy): it is compared by presence and copied again whole. A source file leaves only once the card holds it from
// its first byte, so nothing is removed that the card does not hold.
inline std::string carryMarkPath(const std::string& chat) { return std::string(nimbus::orch::tx::kTxRoot) + "/" + chat + ".carry"; }

struct CarryMark {
  char kind = 0;          // 0 none, 'f' a flash folder's copy, 'm' the card's own conversation's move
  std::string folder;     // 'f': the flash folder
  uint32_t from = 0, to = 0;
};

// The marker of `chat`; false: the card cannot tell (a read that failed while the file is there).
inline bool readCarryMark(nimbus::orch::tx::TxFiles& card, const std::string& chat, CarryMark& m) {
  m = CarryMark{};
  char buf[128];
  size_t got = 0;
  if (!card.readAt(carryMarkPath(chat), 0, buf, sizeof buf - 1, got)) {
    std::vector<std::string> names;
    if (!card.list(nimbus::orch::tx::kTxRoot, names)) return false;
    return std::find(names.begin(), names.end(), chat + ".carry") == names.end();
  }
  // "<kind> <n> <name>\n"; anything else is torn (a cut inside its write, before the step it names began): none.
  char* end = nullptr;
  if (got < 5 || buf[got - 1] != '\n' || buf[1] != ' ') return true;
  const uint32_t n = (uint32_t)std::strtoul(buf + 2, &end, 10);
  if (end == buf + 2 || *end != ' ' || end + 2 > buf + got - 1) return true;
  const std::string name(end + 1, buf + got - 1);
  if (buf[0] == 'f') m.kind = 'f', m.folder = name, m.to = n;
  if (buf[0] == 'm') m.kind = 'm', m.from = (uint32_t)std::strtoul(name.c_str(), nullptr, 10), m.to = n;
  return true;
}

// The marker written whole before the step it names: "<kind> <n> <name>".
inline bool writeCarryMark(nimbus::orch::tx::TxFiles& card, const std::string& chat, char kind, const std::string& name,
                           uint32_t n) {
  char line[96];
  const int len = std::snprintf(line, sizeof line, "%c %u %s\n", kind, (unsigned)n, name.c_str());
  return len > 0 && (size_t)len < sizeof line && card.writeWhole(carryMarkPath(chat), std::string(line, (size_t)len));
}

// 1: the file `big` starts with every byte of `small`; 0: it does not; -1: a read failed.
inline int startsWith(nimbus::orch::tx::TxFiles& bf, const std::string& big, nimbus::orch::tx::TxFiles& sf,
                      const std::string& small) {
  size_t bs = 0, ss = 0;
  if (!bf.size(big, bs) || !sf.size(small, ss)) return -1;
  if (ss > bs) return 0;
  std::string x(4096, '\0');
  for (size_t at = 0; at < ss;) {
    const size_t want = std::min<size_t>(2048, ss - at);
    size_t gx = 0, gy = 0;
    if (!sf.readAt(small, at, &x[0], want, gx) || !bf.readAt(big, at, &x[2048], want, gy) || gx != want || gy != want)
      return -1;
    if (std::memcmp(x.data(), x.data() + 2048, want) != 0) return 0;
    at += want;
  }
  return 1;
}

enum class CopyState : uint8_t { Empty, Whole, Part, Other, Unknown };

// 1: every file of `a` (names `an`) is in `b` (names `bn`) and the one there starts with all of its bytes (a cache:
// is there); 0: not; -1: a read failed.
inline int covers(nimbus::orch::tx::TxFiles& af, const std::string& a, const std::vector<std::string>& an,
                  nimbus::orch::tx::TxFiles& bf, const std::string& b, const std::vector<std::string>& bn) {
  for (const std::string& f : an) {
    if (std::find(bn.begin(), bn.end(), f) == bn.end()) return 0;
    const int s = carryCache(f) ? 1 : startsWith(bf, b + "/" + f, af, a + "/" + f);
    if (s != 1) return s;
  }
  return 1;
}

// What the folder `dst` holds of the folder `src` (files `files`, not empty): see the block above. Whole: it holds
// every source file from the first byte; Part: each of its files is the start of its source.
inline CopyState copyState(nimbus::orch::tx::TxFiles& sf, const std::string& src, const std::vector<std::string>& files,
                           nimbus::orch::tx::TxFiles& df, const std::string& dst) {
  std::vector<std::string> have;
  if (!folderFiles(df, dst, have)) return CopyState::Unknown;
  if (have.empty()) return CopyState::Empty;
  const int whole = covers(sf, src, files, df, dst, have);
  const int part = whole == 0 ? covers(df, dst, have, sf, src, files) : 0;
  if (whole < 0 || part < 0) return CopyState::Unknown;
  return whole ? CopyState::Whole : part ? CopyState::Part : CopyState::Other;
}

// The files of `src` into `dst`, each finished from where the card's copy ends (copyState said Empty or Part); a
// cache file is copied again whole.
inline bool copyInto(nimbus::orch::tx::TxFiles& sf, const std::string& src, const std::vector<std::string>& files,
                     nimbus::orch::tx::TxFiles& df, const std::string& dst, uint64_t& bytes) {
  for (const std::string& f : files) {
    const std::string to = dst + "/" + f;
    size_t have = 0;
    bool there = df.size(to, have);
    if (there && carryCache(f)) {
      if (!df.remove(to)) return false;
      there = false;
    }
    if (!carryFile(sf, df, src + "/" + f, to, bytes, there ? have : 0)) return false;
  }
  return true;
}

// The source folder's files removed once the card holds them: its b/ payloads first, its head last.
inline bool dropCarried(nimbus::orch::tx::TxFiles& from, const std::string& dir, const std::vector<std::string>& files) {
  bool all = true;
  for (int pass = 0; pass < 3; ++pass)
    for (const std::string& f : files)
      if ((f.rfind("b/", 0) == 0 ? 0 : carryCache(f) ? 2 : 1) == pass) all = from.remove(dir + "/" + f) && all;
  return all;
}

// The card's copy of conversation `from` removed once conversation `to` holds all of it from the first byte (a
// cache: when `to` has one); false when it does not, or a file stays.
inline bool dropCovered(nimbus::orch::tx::TxFiles& card, const std::string& chat, uint32_t from, uint32_t to) {
  const std::string a = conversationDir(chat, from);
  std::vector<std::string> files;
  if (!folderFiles(card, a, files)) return false;
  return files.empty() ||
         (copyState(card, a, files, card, conversationDir(chat, to)) == CopyState::Whole && dropCarried(card, a, files));
}

// True when conversation n+1 of `chat` holds anything (a carried one above n); a failed read counts as yes.
inline bool usedAbove(nimbus::orch::tx::TxFiles& card, const std::string& chat, uint32_t n) {
  return cardHasConversation(card, chat, n + 1);
}

// Item 4 (ruling 133 item 4): the card's own conversation `at` (> 0) goes above every carried one, so they are
// earlier conversations search reaches: copied to `to`, the number moved to it, then the old copy removed (each
// file once the new folder holds it), the marker last. Resumed from a marker "m from to" a cut left (`at` is the
// card's number now; set to `to` once that is stored). False: a step failed, the marker stays for the next boot.
inline bool finishMove(nimbus::orch::tx::TxFiles& card, const std::string& chat, uint32_t from, uint32_t to,
                       uint32_t& at, uint64_t& bytes) {
  const std::string a = conversationDir(chat, from), b = conversationDir(chat, to);
  std::vector<std::string> files;
  if (!folderFiles(card, a, files)) return false;
  if (!files.empty()) {
    const CopyState c = copyState(card, a, files, card, b);
    if (c == CopyState::Unknown) return false;
    if (at == from && c != CopyState::Other) {   // the number has not moved: finish the copy, move it, drop the old
      // copyInto also when whole: the head (compared by presence) is copied again, so a pin set since is kept.
      if (!copyInto(card, a, files, card, b, bytes)) {   // E2-Z44: a full card: the move is undone, own stays
        uncarry(card, b, files);
        return card.remove(carryMarkPath(chat)), false;
      }
      if (!storeGeneration(card, chat, to)) return false;
      at = to;
      if (!dropCovered(card, chat, from, to)) return false;
    } else if (c == CopyState::Whole) {   // moved: the old copy's files leave
      if (!dropCovered(card, chat, from, to)) return false;
    } else if (at != from && at != to && c == CopyState::Part) {   // a /clear moved on before the copy was whole
      uncarry(card, b, files);   // the part's files are named as the old copy's
    }   // anything else holds nothing of the move (a stale marker)
  }
  (void)card.remove(carryMarkPath(chat));
  return true;
}

// The single-use steps of carryChat, split for reading, are folded back into it (no call frames in the image).
#if defined(__GNUC__)
#define NIMBUS_CARRY_STEP inline __attribute__((always_inline))
#else
#define NIMBUS_CARRY_STEP inline
#endif

// One chat's carry in progress.
struct ChatCarry {
  nimbus::orch::tx::TxFiles& flash;
  nimbus::orch::tx::TxFiles& card;
  const std::string& chat;
  uint32_t at = 0, cursor = 0, carried = 0;
  bool cardOwn = false, current = false;
  bool keepFirst = false;   // E2-CARD1: the card's first conversation is kept for the import (none goes on)
  bool clear = false;       // E2-SML3: a /clear made on flash is carried out: the card's empty conversation ends too
  CarryMark mark;
};

// What the host answers about a chat, and does for it.
using CarryImportDue = std::function<bool(const std::string& chat)>;
struct CarryAsk {
  CarryImportDue importDue;      // the earlier engine's conversation of the chat is due for import (carryConversations)
  // E2-SML3, asked in its place for a chat cleared on flash: does the card hold rows an earlier engine wrote for it? Rows
  // engine 2 holds for the import alone are from before that /clear. Null: importDue's answer.
  CarryImportDue earlierRows;
  // E2-SML3: write the device's /clear row for the chat into the card's history. False: it could not; nothing of the chat
  // moves then, and the next boot tries again.
  std::function<bool(const std::string& chat)> cleared;
};

// Each flash folder's files, in number order; the listing stops at the first folder that cannot be read.
NIMBUS_CARRY_STEP std::vector<std::vector<std::string>> flashLists(nimbus::orch::tx::TxFiles& flash,
                                                        const std::vector<std::pair<uint32_t, std::string>>& mine) {
  std::vector<std::vector<std::string>> lists;
  for (const auto& m : mine) {
    lists.emplace_back();
    if (!folderFiles(flash, std::string(nimbus::orch::tx::kTxRoot) + "/" + m.second, lists.back())) {
      lists.pop_back();
      break;
    }
  }
  return lists;
}

// The flash conversations from folder `i` on that stay on flash (and the folders that could not be listed).
inline uint32_t keptFrom(size_t folders, const std::vector<std::vector<std::string>>& lists, size_t i) {
  uint32_t k = (uint32_t)(folders - lists.size());
  for (; i < lists.size(); ++i) k += !lists[i].empty();
  return k;
}

// Where flash folder `name` goes: the marker's number when the card holds its copy or part of it, else a new free
// number, the marker written first. False: the card cannot tell, or refused.
NIMBUS_CARRY_STEP bool carryTarget(ChatCarry& c, const std::string& name, const std::string& src,
                        const std::vector<std::string>& files, uint32_t& n, CopyState& st) {
  n = 0;
  st = CopyState::Empty;
  if (c.mark.kind == 'f' && c.mark.folder == name) {   // this folder's copy a cut left
    st = copyState(c.flash, src, files, c.card, conversationDir(c.chat, c.mark.to));
    if (st == CopyState::Unknown) return false;
    if (st != CopyState::Other) return n = c.mark.to, true;
  }
  st = CopyState::Empty;
  if (!freeGeneration(c.card, c.chat, c.cursor, n) || !writeCarryMark(c.card, c.chat, 'f', name, n)) return false;
  c.mark.kind = 'f', c.mark.folder = name, c.mark.to = n;
  return true;
}

enum class FolderStep : uint8_t { Next, Stop, Undropped };

// One flash folder to the card, then off flash. The import's marker stays behind (E2-SML3 U12): it names rows of the store it
// ran over, and the flash tier's own store numbers them for itself. A carried conversation goes on without one, and the
// import looks anew. `all`: the folder's files; one that holds a marker alone is a conversation all the same.
NIMBUS_CARRY_STEP FolderStep carryOne(ChatCarry& c, const std::string& name, const std::vector<std::string>& all, bool newest,
                           CarryReport& r) {
  std::vector<std::string> files;
  std::copy_if(all.begin(), all.end(), std::back_inserter(files), [](const std::string& f) { return !importMarker(f); });
  const std::string src = std::string(nimbus::orch::tx::kTxRoot) + "/" + name;
  uint32_t n = 0;
  CopyState st = CopyState::Empty;
  if (!carryTarget(c, name, src, files, n, st)) return FolderStep::Stop;
  const std::string dst = conversationDir(c.chat, n);
  if (st != CopyState::Whole && !copyInto(c.flash, src, files, c.card, dst, r.bytes)) {
    if (n != c.at) uncarry(c.card, dst, files);
    return FolderStep::Stop;
  }
  // The card had none of its own: the newest becomes current, its number stored BEFORE its flash copy leaves
  // (a refused number keeps the flash copy and the owner gets the kept line).
  if (!c.cardOwn && newest && !c.keepFirst) {
    if (!storeGeneration(c.card, c.chat, n)) {
      if (st != CopyState::Whole) uncarry(c.card, dst, files);
      return FolderStep::Stop;
    }
    c.at = n;
  }
  c.current = c.current || n == c.at;
  c.cursor = std::max(c.cursor, n);
  // A removal that fails leaves the marker naming this folder: it counts as kept (E2-Z44), and the next boot finds
  // the copy whole, removes the rest and counts it once.
  if (!dropCarried(c.flash, src, all)) return FolderStep::Undropped;
  ++c.carried;
  ++r.conversations;
  return FolderStep::Next;
}

// Item 4: the card's own conversation goes above the carried ones (number 0 holds the earlier engine's rows and
// stays: the carried ones sit above it, where search reaches them too, E2-CARD1). True when its marker is on the card (a move that
// fails is finished at the next boot).
NIMBUS_CARRY_STEP bool moveOwnAbove(ChatCarry& c, CarryReport& r) {
  uint32_t to = 0;
  if (!c.cardOwn || c.current || !c.at || !usedAbove(c.card, c.chat, c.at) ||
      !freeGeneration(c.card, c.chat, c.cursor, to))
    return false;
  if (!writeCarryMark(c.card, c.chat, 'm', std::to_string(c.at), to)) return false;
  (void)finishMove(c.card, c.chat, c.at, to, c.at, r.bytes);   // `at` follows the number once stored
  return true;
}

// One chat's flash conversations to the card (see the header). Returns false when one stays on flash.
// The chat's folders among `folders`, in number order.
NIMBUS_CARRY_STEP std::vector<std::pair<uint32_t, std::string>> chatFolders(const std::string& chat,
                                                                  const std::vector<std::string>& folders) {
  std::vector<std::pair<uint32_t, std::string>> mine;
  for (const std::string& f : folders) {
    uint32_t n = 0;
    if (folderNumber(chat, f, n)) mine.emplace_back(n, f);
  }
  std::sort(mine.begin(), mine.end());
  return mine;
}

// The card's number and marker of the chat, and a move a cut left finished first; false: not now.
NIMBUS_CARRY_STEP bool carryStart(ChatCarry& c, CarryReport& r) {
  if (readGeneration(c.card, c.chat, c.at) == GenRead::Unknown || !readCarryMark(c.card, c.chat, c.mark)) return false;
  if (c.mark.kind != 'm') return true;
  if (!finishMove(c.card, c.chat, c.mark.from, c.mark.to, c.at, r.bytes)) return false;
  c.mark = CarryMark{};
  return true;
}

// The number of the chat's current conversation on the internal flash; one that does not read: its highest folder's.
NIMBUS_CARRY_STEP uint32_t flashNumber(ChatCarry& c, const std::vector<std::pair<uint32_t, std::string>>& mine) {
  uint32_t n = 0;
  if (readGeneration(c.flash, c.chat, n) != GenRead::Unknown) return n;
  return mine.empty() ? 0 : mine.back().first;
}

// E2-SML3: a /clear made on flash (`ended`: the number it gave) is carried out on the card where nothing was said in the
// card's current conversation: the row, then a fresh, empty number above everything the card holds or a cut copy has taken,
// before anything is copied. What was said after that /clear becomes current when it is on the card; until then, and when
// nothing was, the fresh number is, so neither the talk it ended nor a message held before it can come back. False: the
// card did not take it; nothing of the chat moves, and the next boot tries again.
NIMBUS_CARRY_STEP bool carryClear(ChatCarry& c, uint32_t ended, const CarryAsk& ask, CarryReport& r) {
  c.clear = ended > 0 && !c.keepFirst && !cardConversationSays(c.card, c.chat, c.at);
  if (!c.clear) return true;
  uint32_t n = 0;
  if ((ask.cleared && !ask.cleared(c.chat)) ||
      !freeGeneration(c.card, c.chat, std::max(c.at, c.mark.kind == 'f' ? c.mark.to : 0u), n) ||
      !storeGeneration(c.card, c.chat, n))
    return false;
  c.at = n;
  c.cardOwn = false;
  ++r.cleared;
  return true;
}

// What the card holds of the chat, read once, before anything is copied. False: carryClear's.
NIMBUS_CARRY_STEP bool carryOpen(ChatCarry& c, uint32_t ended, const CarryAsk& ask, CarryReport& r) {
  c.cardOwn = cardHasConversation(c.card, c.chat, c.at);
  const CarryImportDue& due = ended && ask.earlierRows ? ask.earlierRows : ask.importDue;
  c.keepFirst = c.at == 0 && !c.cardOwn && due && due(c.chat);   // number 0 empty: no import was completed there
  if (!carryClear(c, ended, ask, r)) return false;
  c.cursor = c.at;
  return true;
}

// The flash folder whose conversation may go on as the current one: the newest that holds files; none (lists.size()) when a
// /clear made there ended it.
NIMBUS_CARRY_STEP size_t goingOn(const ChatCarry& c, const std::vector<std::pair<uint32_t, std::string>>& mine,
                                 const std::vector<std::vector<std::string>>& lists, uint32_t ended) {
  size_t newest = lists.size();
  for (size_t j = 0; j < lists.size(); ++j)
    if (!lists[j].empty()) newest = j;
  return c.clear && newest < lists.size() && mine[newest].first < ended ? lists.size() : newest;
}

// What the owner's line counts for the chat, then the marker and the flash number leave.
NIMBUS_CARRY_STEP void carryEnd(ChatCarry& c, bool moving, CarryReport& r) {
  if (c.carried && c.current) ++r.current;
  if (c.carried && !c.current) ++r.stayed, r.unreached += usedAbove(c.card, c.chat, c.at);
  if (c.mark.kind == 'f' && !moving) (void)c.card.remove(carryMarkPath(c.chat));
  (void)c.flash.remove(generationPath(c.chat));
  (void)c.flash.remove(generationPath(c.chat) + ".tmp");
}

inline bool carryChat(nimbus::orch::tx::TxFiles& flash, nimbus::orch::tx::TxFiles& card, const std::string& chat,
                      const std::vector<std::string>& folders, CarryReport& r, const CarryAsk& ask) {
  const std::vector<std::pair<uint32_t, std::string>> mine = chatFolders(chat, folders);
  const std::vector<std::vector<std::string>> lists = flashLists(flash, mine);
  ChatCarry c{flash, card, chat};
  const uint32_t ended = flashNumber(c, mine);   // the number a /clear made on flash gave (0: none was)
  if (!carryStart(c, r) || !carryOpen(c, ended, ask, r)) return r.kept += keptFrom(mine.size(), lists, 0), false;
  const size_t newest = goingOn(c, mine, lists, ended);
  size_t i = 0;
  FolderStep step = FolderStep::Next;
  for (; i < lists.size() && step == FolderStep::Next; ++i)
    if (!lists[i].empty()) step = carryOne(c, mine[i].second, lists[i], i == newest, r);
  if (step != FolderStep::Next) --i;   // that folder stays on flash (or part of it: E2-Z44)
  r.kept += keptFrom(mine.size(), lists, i);
  if (step != FolderStep::Next || lists.size() < mine.size()) return false;
  carryEnd(c, moveOwnAbove(c, r), r);
  return true;
}

// Lane E2-CARD1 (CUM-1037), decided per chat from the card itself: is the earlier engine's conversation of `chat` due
// for import (the card's earlier-engine store holds rows of it)? That import runs only in a chat's first conversation (a
// later one takes only what engine 2 held for the chat since its /clear, E2-SML3), so a chat whose import is due and whose
// card holds no conversation yet (number 0 empty, none stored) keeps number 0 as its current one, for the import at the
// next start, and its flash conversations go in as earlier, closed ones (search reaches them from the current one,
// plain_history.cpp). A marker an import over the flash tier's own store left (a card-less start with no evidence of the
// card, ChatBindingDeps::importHeld unset) does not go along (carryOne). A chat with nothing to import, or one the
// card already holds (a later number current, as v6.0.0 left some), goes on as before: its newest flash conversation
// current, or the card's own.
// E2-SML3: every chat with a number on flash is visited too, with or without a folder there.
inline CarryReport carryConversations(nimbus::orch::tx::TxFiles& flash, nimbus::orch::tx::TxFiles& card,
                                      const std::vector<std::string>& folders, const CarryAsk& ask = CarryAsk{}) {
  CarryReport r;
  std::vector<std::string> chats = carryChats(folders);
  for (const std::string& chat : numberedChats(flash))
    if (std::find(chats.begin(), chats.end(), chat) == chats.end()) chats.push_back(chat);
  for (const std::string& chat : chats) (void)carryChat(flash, card, chat, folders, r, ask);
  return r;
}

// The members' notes: `card` with every key of `flash` set to the flash value (newer), the card's other keys kept,
// in the card's order then the flash's new keys. A line that does not parse is kept as it is.
inline std::string mergeNotes(const std::string& card, const std::string& flash) {
  std::vector<nimbus::orch::notes::Note> fresh;
  std::vector<std::string> odd;
  auto lines = [](const std::string& text, const std::function<void(const std::string&)>& fn) {
    for (size_t at = 0; at < text.size();) {
      size_t end = text.find('\n', at);
      if (end == std::string::npos) end = text.size();
      if (end > at) fn(text.substr(at, end - at));
      at = end + 1;
    }
  };
  lines(flash, [&](const std::string& l) {
    nimbus::orch::notes::Note n;
    if (nimbus::orch::notes::parseLine(l, n)) fresh.push_back(n);
    else odd.push_back(l);
  });
  std::string out;
  std::vector<bool> used(fresh.size(), false);
  lines(card, [&](const std::string& l) {
    nimbus::orch::notes::Note n;
    if (nimbus::orch::notes::parseLine(l, n)) {
      for (size_t i = 0; i < fresh.size(); ++i)
        if (fresh[i].key == n.key) n = fresh[i], used[i] = true;
      out += nimbus::orch::notes::formatLine(n) + "\n";
    } else {
      out += l + "\n";
    }
  });
  for (size_t i = 0; i < fresh.size(); ++i)
    if (!used[i]) out += nimbus::orch::notes::formatLine(fresh[i]) + "\n";
  for (const std::string& l : odd)
    if (card.find(l) == std::string::npos) out += l + "\n";
  return out;
}

}  // namespace plain
}  // namespace agent

#undef NIMBUS_CARRY_STEP

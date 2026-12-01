#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <functional>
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
//     cannot move, and the owner is told search reaches the carried ones after the next /clear.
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
  uint32_t unreached = 0;       // E2-Z37: of those, chats whose carried ones search reaches only after a /clear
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

// True when the card's current conversation of `chat` (number `at`) holds anything: the card's own state wins.
inline bool cardHasConversation(nimbus::orch::tx::TxFiles& card, const std::string& chat, uint32_t at) {
  std::vector<std::string> files;
  return !folderFiles(card, conversationDir(chat, at), files) || !files.empty();   // cannot tell: as if it has one
}

// ---- E2-Z37 (review item 5): exactly once, restartable at every step ------------------------------------------
// The carry knows a copy it made earlier by comparing bytes, pointed at by a marker on the card,
// /mem/tx/<chat>.carry: "f <flash folder> <n>" is written before a flash folder is copied to the card's number n,
// "m <from> <to>" before the card's own conversation is copied from number `from` to `to`. A cut leaves the marker,
// and the next boot looks at that number only: a copy that holds every source file from its first byte (the card's
// copy may have grown since) is whole and is not copied again; one whose every file is the start of its source is
// finished from where it stopped; anything else is not the carry's (a /clear took the number since): the marker is
// stale and a new number is taken. head.json is a cache (rebuilt from the segments; the pins kept in it go with the
// copy): it is compared by presence and copied again whole. A source file leaves only once the card holds it from
// its first byte, so nothing is removed that the card does not hold.
inline std::string carryMarkPath(const std::string& chat) { return std::string(nimbus::orch::tx::kTxRoot) + "/" + chat + ".carry"; }
inline bool carryCache(const std::string& f) { return f == "head.json" || f == "head.json.tmp"; }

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
  if (!card.readAt(carryMarkPath(chat), 0, buf, sizeof buf, got)) {
    std::vector<std::string> names;
    if (!card.list(nimbus::orch::tx::kTxRoot, names)) return false;
    return std::find(names.begin(), names.end(), chat + ".carry") == names.end();
  }
  const std::string text(buf, got);
  const size_t a = text.find(' '), b = text.find(' ', a == std::string::npos ? a : a + 1), e = text.find('\n');
  if (a != 1 || b == std::string::npos || e == std::string::npos || e < b + 2 ||
      text.find_first_not_of("0123456789", b + 1) != e)
    return true;   // torn (a cut inside its write, before the step it names began): no marker
  const std::string mid = text.substr(2, b - 2);
  const uint32_t n = (uint32_t)std::strtoul(text.c_str() + b + 1, nullptr, 10);
  if (text[0] == 'f' && !mid.empty()) m.kind = 'f', m.folder = mid, m.to = n;
  if (text[0] == 'm' && !mid.empty() && mid.find_first_not_of("0123456789") == std::string::npos)
    m.kind = 'm', m.from = (uint32_t)std::strtoul(mid.c_str(), nullptr, 10), m.to = n;
  return true;
}

// 1: the file `big` starts with every byte of `small`; 0: it does not; -1: a read failed.
inline int startsWith(nimbus::orch::tx::TxFiles& bf, const std::string& big, nimbus::orch::tx::TxFiles& sf,
                      const std::string& small) {
  size_t bs = 0, ss = 0;
  if (!bf.size(big, bs) || !sf.size(small, ss)) return -1;
  if (ss > bs) return 0;
  std::string x(2048, '\0'), y(2048, '\0');
  for (size_t at = 0; at < ss;) {
    const size_t want = std::min(x.size(), ss - at);
    size_t gx = 0, gy = 0;
    if (!sf.readAt(small, at, &x[0], want, gx) || !bf.readAt(big, at, &y[0], want, gy) || gx != want || gy != want)
      return -1;
    if (x.compare(0, want, y, 0, want) != 0) return 0;
    at += want;
  }
  return 1;
}

enum class CopyState : uint8_t { Empty, Whole, Part, Other, Unknown };

// What the folder `dst` holds of the folder `src` (files `files`, not empty): see the block above.
inline CopyState copyState(nimbus::orch::tx::TxFiles& sf, const std::string& src, const std::vector<std::string>& files,
                           nimbus::orch::tx::TxFiles& df, const std::string& dst) {
  std::vector<std::string> have;
  if (!folderFiles(df, dst, have)) return CopyState::Unknown;
  if (have.empty()) return CopyState::Empty;
  auto in = [](const std::vector<std::string>& v, const std::string& f) { return std::find(v.begin(), v.end(), f) != v.end(); };
  bool whole = true;
  for (const std::string& f : files) {
    if (!in(have, f)) {
      whole = false;
      break;
    }
    if (carryCache(f)) continue;
    const int s = startsWith(df, dst + "/" + f, sf, src + "/" + f);
    if (s < 0) return CopyState::Unknown;
    if (!s) {
      whole = false;
      break;
    }
  }
  if (whole) return CopyState::Whole;
  for (const std::string& f : have) {
    if (!in(files, f)) return CopyState::Other;
    if (carryCache(f)) continue;
    const int s = startsWith(sf, src + "/" + f, df, dst + "/" + f);
    if (s < 0) return CopyState::Unknown;
    if (!s) return CopyState::Other;
  }
  return CopyState::Part;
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
inline bool dropCarried(nimbus::orch::tx::TxFiles& from, const std::string& dir, std::vector<std::string> files) {
  std::stable_partition(files.begin(), files.end(), [](const std::string& f) { return f.rfind("b/", 0) == 0; });
  std::stable_partition(files.begin(), files.end(), [](const std::string& f) { return !carryCache(f); });
  bool all = true;
  for (const std::string& f : files) all = from.remove(dir + "/" + f) && all;
  return all;
}

// The card's files of conversation `from` that conversation `to` holds from their first byte (a cache: when `to`
// has one), removed; false when one stays.
inline bool dropCovered(nimbus::orch::tx::TxFiles& card, const std::string& chat, uint32_t from, uint32_t to) {
  const std::string a = conversationDir(chat, from), b = conversationDir(chat, to);
  std::vector<std::string> files, gone;
  if (!folderFiles(card, a, files)) return false;
  bool all = true;
  for (const std::string& f : files) {
    size_t n = 0;
    const int s = carryCache(f) ? (card.size(b + "/" + f, n) ? 1 : -1) : startsWith(card, b + "/" + f, card, a + "/" + f);
    if (s == 1) gone.push_back(f);
    else all = false;
  }
  return dropCarried(card, a, gone) && all;
}

// True when conversation n+1 of `chat` holds anything (a carried one above n); a failed read counts as yes.
inline bool usedAbove(nimbus::orch::tx::TxFiles& card, const std::string& chat, uint32_t n) {
  std::vector<std::string> files;
  return !folderFiles(card, conversationDir(chat, n + 1), files) || !files.empty();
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
      if (!copyInto(card, a, files, card, b, bytes)) return false;
      if (!storeGeneration(card, chat, to)) return false;
      at = to;
      if (!dropCovered(card, chat, from, to)) return false;
    } else if (c == CopyState::Whole) {   // moved: the old copy's files leave
      if (!dropCovered(card, chat, from, to)) return false;
    } else if (at != from && at != to && c == CopyState::Part) {   // a /clear moved on before the copy was whole
      std::vector<std::string> part;
      if (!folderFiles(card, b, part)) return false;
      uncarry(card, b, part);
    }   // anything else holds nothing of the move (a stale marker)
  }
  (void)card.remove(carryMarkPath(chat));
  return true;
}

// The first number above `from` that is free with nothing used right above it (above every carried one).
inline bool topFree(nimbus::orch::tx::TxFiles& card, const std::string& chat, uint32_t from, uint32_t& out) {
  for (int i = 0; i < 8; ++i) {
    if (!freeGeneration(card, chat, from, out)) return false;
    if (!usedAbove(card, chat, out)) return true;
    from = out + 1;
  }
  return false;
}

// One chat's carry in progress.
struct ChatCarry {
  nimbus::orch::tx::TxFiles& flash;
  nimbus::orch::tx::TxFiles& card;
  const std::string& chat;
  uint32_t at = 0, cursor = 0, carried = 0;
  bool cardOwn = false, current = false;
  CarryMark mark;
};

// Each flash folder's files, in number order; the listing stops at the first folder that cannot be read.
inline std::vector<std::vector<std::string>> flashLists(nimbus::orch::tx::TxFiles& flash,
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
inline bool carryTarget(ChatCarry& c, const std::string& name, const std::string& src,
                        const std::vector<std::string>& files, uint32_t& n, CopyState& st) {
  n = 0;
  st = CopyState::Empty;
  if (c.mark.kind == 'f' && c.mark.folder == name) {   // this folder's copy a cut left
    st = copyState(c.flash, src, files, c.card, conversationDir(c.chat, c.mark.to));
    if (st == CopyState::Unknown) return false;
    if (st != CopyState::Other) return n = c.mark.to, true;
  }
  st = CopyState::Empty;
  if (!freeGeneration(c.card, c.chat, c.cursor, n) ||
      !c.card.writeWhole(carryMarkPath(c.chat), "f " + name + " " + std::to_string(n) + "\n"))
    return false;
  c.mark.kind = 'f', c.mark.folder = name, c.mark.to = n;
  return true;
}

enum class FolderStep : uint8_t { Next, Stop, Undropped };

// One flash folder to the card, then off flash.
inline FolderStep carryOne(ChatCarry& c, const std::string& name, const std::vector<std::string>& files, bool newest,
                           CarryReport& r) {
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
  if (!c.cardOwn && newest) {
    if (!storeGeneration(c.card, c.chat, n)) {
      if (st != CopyState::Whole) uncarry(c.card, dst, files);
      return FolderStep::Stop;
    }
    c.at = n;
  }
  c.current = c.current || n == c.at;
  c.cursor = std::max(c.cursor, n);
  ++c.carried;
  ++r.conversations;
  // A removal that fails leaves the marker naming this folder: the next boot finds the copy whole and removes the rest.
  return dropCarried(c.flash, src, files) ? FolderStep::Next : FolderStep::Undropped;
}

// Item 4: the card's own conversation goes above the carried ones (number 0 holds the earlier engine's rows and
// stays: the carried ones are reached after the next /clear). True when its marker is on the card (a move that
// fails is finished at the next boot).
inline bool moveOwnAbove(ChatCarry& c, CarryReport& r) {
  uint32_t to = 0;
  if (!c.cardOwn || c.current || !c.at || !usedAbove(c.card, c.chat, c.at) || !topFree(c.card, c.chat, c.cursor, to))
    return false;
  if (!c.card.writeWhole(carryMarkPath(c.chat), "m " + std::to_string(c.at) + " " + std::to_string(to) + "\n"))
    return false;
  (void)finishMove(c.card, c.chat, c.at, to, c.at, r.bytes);   // `at` follows the number once stored
  return true;
}

// One chat's flash conversations to the card (see the header). Returns false when one stays on flash.
// The chat's folders among `folders`, in number order.
inline std::vector<std::pair<uint32_t, std::string>> chatFolders(const std::string& chat,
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
inline bool carryStart(ChatCarry& c, CarryReport& r) {
  if (readGeneration(c.card, c.chat, c.at) == GenRead::Unknown || !readCarryMark(c.card, c.chat, c.mark)) return false;
  if (c.mark.kind != 'm') return true;
  if (!finishMove(c.card, c.chat, c.mark.from, c.mark.to, c.at, r.bytes)) return false;
  c.mark = CarryMark{};
  return true;
}

// What the owner's line counts for the chat, then the marker and the flash number leave.
inline void carryEnd(ChatCarry& c, bool moving, CarryReport& r) {
  if (c.carried && c.current) ++r.current;
  if (c.carried && !c.current) ++r.stayed, r.unreached += usedAbove(c.card, c.chat, c.at);
  if (c.mark.kind == 'f' && !moving) (void)c.card.remove(carryMarkPath(c.chat));
  (void)c.flash.remove(generationPath(c.chat));
  (void)c.flash.remove(generationPath(c.chat) + ".tmp");
}

inline bool carryChat(nimbus::orch::tx::TxFiles& flash, nimbus::orch::tx::TxFiles& card, const std::string& chat,
                      const std::vector<std::string>& folders, CarryReport& r) {
  const std::vector<std::pair<uint32_t, std::string>> mine = chatFolders(chat, folders);
  const std::vector<std::vector<std::string>> lists = flashLists(flash, mine);
  ChatCarry c{flash, card, chat};
  if (!carryStart(c, r)) return r.kept += keptFrom(mine.size(), lists, 0), false;
  c.cardOwn = cardHasConversation(card, chat, c.at);   // read once, before anything is copied
  c.cursor = c.at;
  size_t newest = lists.size(), i = 0;
  for (size_t j = 0; j < lists.size(); ++j)
    if (!lists[j].empty()) newest = j;
  FolderStep step = FolderStep::Next;
  for (; i < lists.size() && step == FolderStep::Next; ++i)
    if (!lists[i].empty()) step = carryOne(c, mine[i].second, lists[i], i == newest, r);
  if (step == FolderStep::Stop) --i;   // that folder stays on flash
  r.kept += keptFrom(mine.size(), lists, i);
  if (step != FolderStep::Next || lists.size() < mine.size()) return false;
  carryEnd(c, moveOwnAbove(c, r), r);
  return true;
}

inline CarryReport carryConversations(nimbus::orch::tx::TxFiles& flash, nimbus::orch::tx::TxFiles& card,
                                      const std::vector<std::string>& folders) {
  CarryReport r;
  for (const std::string& chat : carryChats(folders)) (void)carryChat(flash, card, chat, folders, r);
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

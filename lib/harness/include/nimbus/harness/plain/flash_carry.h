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
//     file to the card as that chat's next free conversation numbers after the card's own, as earlier
//     conversations that search reaches. E2-Z24 (ruling 133 item 4 as written): when the card has a conversation
//     of its own (its current folder holds anything) it STAYS the current one and the card's number does not
//     move; only when the card has none does the newest flash conversation become current (the number moves to
//     it, once every folder is on the card). A retry after a cut finds the card's current folder used (the
//     carried one, or what the person said since) and so never puts an old flash conversation in front of it.
//     The copy stops at the first failure (a later folder never goes ahead of an earlier one), and a failed
//     copy's files on the card are removed again (no partial folder for search). A flash folder is removed only
//     once every file of it is on the card byte for byte, its b/ payloads first and its head last; a chat whose
//     card number cannot be read, or a copy that fails, stays on flash (tried again at the next boot).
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
inline CarryEnding carryEnding(const CarryReport& r) { return r.current ? CarryEnding::Newest : CarryEnding::Own; }

// One file whole from `from` to `to` (4 KB slices); false on any short read or refused write.
inline bool carryFile(nimbus::orch::tx::TxFiles& from, nimbus::orch::tx::TxFiles& to, const std::string& src,
                      const std::string& dst, uint64_t& bytes) {
  size_t size = 0;
  if (!from.size(src, size)) return false;
  std::string buf(4096, '\0');
  size_t done = 0;
  if (size == 0 && !to.writeWhole(dst, std::string())) return false;
  while (done < size) {
    size_t got = 0;
    const size_t want = std::min(buf.size(), size - done);
    if (!from.readAt(src, done, &buf[0], want, got) || got != want || !to.append(dst, buf.data(), got)) return false;
    done += got;
  }
  size_t back = 0;
  if (!to.size(dst, back) || back != size) return false;
  bytes += size;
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

// The files of `dir` on `card` that a failed copy wrote: removed again, so no partial folder is left for search.
inline void uncarry(nimbus::orch::tx::TxFiles& card, const std::string& dir, const std::vector<std::string>& files) {
  for (const std::string& f : files) (void)card.remove(dir + "/" + f);
}

// True when the card's current conversation of `chat` (number `at`) holds anything: the card's own state wins.
inline bool cardHasConversation(nimbus::orch::tx::TxFiles& card, const std::string& chat, uint32_t at) {
  std::vector<std::string> files;
  const std::string dir = std::string(nimbus::orch::tx::kTxRoot) + "/" + chat + (at ? "_c" + std::to_string(at) : "");
  return !folderFiles(card, dir, files) || !files.empty();   // cannot tell: as if it has one (never moved)
}

// One flash folder's files to the card's folder `dst`; on a failure the copied ones are removed again.
inline bool carryFolder(nimbus::orch::tx::TxFiles& flash, nimbus::orch::tx::TxFiles& card, const std::string& src,
                        const std::string& dst, const std::vector<std::string>& files, uint64_t& bytes) {
  std::vector<std::string> done;
  uint64_t moved = 0;
  for (const std::string& f : files) {
    if (!carryFile(flash, card, src + "/" + f, dst + "/" + f, moved)) {
      done.push_back(f);   // a short write may have left part of it
      uncarry(card, dst, done);
      return false;
    }
    done.push_back(f);
  }
  bytes += moved;
  return true;
}

// The flash folder's files removed after the copy: its b/ payloads first, its segments and head after, so a cut
// never leaves a head-less fragment that a later carry would take for a conversation.
inline void dropCarried(nimbus::orch::tx::TxFiles& flash, const std::string& dir, std::vector<std::string> files) {
  std::stable_partition(files.begin(), files.end(), [](const std::string& f) { return f.rfind("b/", 0) == 0; });
  for (const std::string& f : files) (void)flash.remove(dir + "/" + f);
}

// One chat's flash conversations to the card (see the header). Returns false when one stays on flash.
inline bool carryChat(nimbus::orch::tx::TxFiles& flash, nimbus::orch::tx::TxFiles& card, const std::string& chat,
                      const std::vector<std::string>& folders, CarryReport& r) {
  std::vector<std::pair<uint32_t, std::string>> mine;
  for (const std::string& f : folders) {
    uint32_t n = 0;
    if (folderNumber(chat, f, n)) mine.emplace_back(n, f);
  }
  std::sort(mine.begin(), mine.end());
  uint32_t at = 0;
  if (readGeneration(card, chat, at) == GenRead::Unknown) return r.kept += (uint32_t)mine.size(), false;
  const bool cardOwn = cardHasConversation(card, chat, at);   // read once, before anything is copied
  const std::string root = std::string(nimbus::orch::tx::kTxRoot) + "/";
  uint32_t cursor = at, last = 0;
  size_t i = 0;
  for (; i < mine.size(); ++i) {
    std::vector<std::string> files;
    uint32_t next = 0;
    const std::string src = root + mine[i].second;
    if (!folderFiles(flash, src, files)) break;
    if (files.empty()) continue;   // nothing stored there (carried before, or never written)
    if (!freeGeneration(card, chat, cursor, next)) break;
    if (!carryFolder(flash, card, src, root + chat + "_c" + std::to_string(next), files, r.bytes)) break;
    cursor = last = next;
    ++r.conversations;
    dropCarried(flash, src, files);
  }
  const bool all = i == mine.size();
  r.kept += (uint32_t)(mine.size() - i);
  // Only a card with no conversation of its own takes the newest flash one as current, and only when every
  // folder is on the card (an interrupted carry never makes an older one current).
  if (all && !cardOwn && last) {
    if (!storeGeneration(card, chat, last)) return false;
    ++r.current;
  }
  if (all) {
    (void)flash.remove(generationPath(chat));
    (void)flash.remove(generationPath(chat) + ".tmp");
  }
  return all;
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

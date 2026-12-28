#pragma once
#include <string>
#include <vector>

#include "nimbus/harness/plain/photo_sight.h"
#include "nimbus/harness/plain/wire.h"
#include "nimbus/orch/turn_images.h"
#include "nimbus/orch/tx/item.h"    // Part
#include "nimbus/orch/tx/rules.h"   // photoNoteShown

// plain/chat_photos.h - a message's photos into an engine-2 turn (lane E2-CHAT). The channel keeps
// each photo's bytes for the turn in the old engine's photo set (nimbus::orch::TurnImages, the
// Telegram intake's agent::vision set); engine 2 gets them as the message's Image parts
// ("p" + the photo's 16-hex ref) and reads the bytes back through its photo hook while the set is
// held. The engine shows a part as pixels in the turn it arrived and while the caps hold it after.
// Lane E2-P-PHOTO: a head that does not take images gets the parts too, each with one description
// as its note (the set's transcribe hook: engine 1's caption walk, vision_caption.cpp, over the
// owner's vision provider), made only then: a seeing head never causes a caption request. The turn
// is marked blind (ChatMessage::photosBlind) and every photo renders as "[photo p<ref> <when>:
// <description>]"; the bytes stay stored, so a later seeing head gets the pixels. Header only,
// host-tested in test_plain_chat_binding.
namespace agent {
namespace plain {

inline std::string photoPartRef(const nimbus::orch::TurnImage& img) { return "p" + img.ref; }

// Photo i's description for a blind head: its fallback segment (made once, on first use) without
// the bracket, whole (lane E2-SAY1: its first 270 bytes stood for a whole receipt, without a mark):
// "(transcribed by <provider>) <text>", or "(not read: <why>)" when no provider could read it.
inline std::string photoCaption(nimbus::orch::TurnImages& set, size_t i) {
  const std::string& fb = set.fallbackOf(i);
  const std::string& tag = set.items[i].tag;
  size_t from = !tag.empty() && fb.compare(0, tag.size(), tag) == 0 ? tag.size() : 0;
  while (from < fb.size() && fb[from] == ' ') ++from;
  return fb.substr(from);
}

// The readings of one message together: about six of 900 tokens; a photo past them has a cut form.
inline constexpr size_t kPhotoNotesMax = 24000;
// What a message's stored line holds beside its text and the notes: ten photos' own fields and the message's.
inline constexpr size_t kPhotoFieldsMax = 2000;

// The notes of one message, made to fit. The message is one stored line with its text (tx::kMaxLineBytes), and a longer
// line is refused whole, so both are counted as they are stored, escapes included. A reading is whole while there is room;
// else it has its short form, which says how the photo is read again; else, beside a text that nearly fills the line, the
// least form, no longer than the 270 bytes a note had before readings were kept whole.
inline void fitPhotoNotes(std::vector<nimbus::orch::tx::Part>& parts, const std::string& text) {
  namespace tx = nimbus::orch::tx;
  const size_t taken = tx::storedBytes(text) + kPhotoFieldsMax;
  const size_t room = taken < tx::kMaxLineBytes ? tx::kMaxLineBytes - taken : 0;
  std::vector<std::string> cut(parts.size());
  size_t sum = 0, whole = 0;
  for (const auto form : {tx::photoNoteShort, tx::photoNoteLeast}) {
    sum = 0;
    for (size_t i = 0; i < parts.size(); ++i) {
      cut[i] = parts[i].note.size() > tx::kPhotoNoteMax ? form(parts[i].note) : parts[i].note;
      sum += tx::storedBytes(cut[i]);
    }
    if (sum <= room) break;
  }
  for (size_t i = 0; i < parts.size(); ++i) {
    std::string& note = parts[i].note;
    const size_t with = sum - tx::storedBytes(cut[i]) + tx::storedBytes(note);
    if (note.size() <= tx::kPhotoNoteMax) continue;
    if (whole + note.size() <= kPhotoNotesMax && with <= room) {
      whole += note.size();
      sum = with;
    } else {
      note.swap(cut[i]);
    }
  }
}

// The Image parts of `set` for a turn on (host, model). A photo the head does not take as an image (seesPhotos) carries
// photoCaption as its note. `text`: the message's text, which stands in the same line.
inline std::vector<nimbus::orch::tx::Part> photoParts(nimbus::orch::TurnImages* set, const std::string& host,
                                                     const std::string& model, const std::string& text) {
  std::vector<nimbus::orch::tx::Part> out;
  if (!set) return out;
  for (size_t i = 0; i < set->items.size(); ++i) {
    const nimbus::orch::TurnImage& img = set->items[i];
    if (!img.bytes || !img.len || img.ref.empty()) continue;
    nimbus::orch::tx::Part p;
    p.kind = nimbus::orch::tx::PartKind::Image;
    p.ref = photoPartRef(img);
    p.mime = img.mime;
    p.bytes = (uint32_t)img.len;
    if (!seesPhotos(host, model, &img.mime, out.size())) p.note = photoCaption(*set, i);
    out.push_back(p);
  }
  fitPhotoNotes(out, text);
  return out;
}

// The message text for a head that takes no images: each attached photo's segment ("... (attached:
// the photo itself is in this message)", not true for it) becomes its bracket alone; the photo's
// own line carries the description. A seeing head, or no set: the text unchanged.
// photoTextBlind: that text whatever the head (lane E2-REP4: kept for a kept message's answer).
inline std::string photoTextBlind(const nimbus::orch::TurnImages* set, const std::string& text) {
  if (!set) return text;
  std::string out = text;
  for (const nimbus::orch::TurnImage& img : set->items) {
    const size_t at = img.segment.empty() || img.tag.empty() ? std::string::npos : out.find(img.segment);
    if (at != std::string::npos) out.replace(at, img.segment.size(), img.tag);
  }
  return out;
}
inline std::string photoText(const nimbus::orch::TurnImages* set, const std::string& host, const std::string& model,
                             const std::string& text) {
  return !set || seesPhotos(host, model) ? text : photoTextBlind(set, text);
}

// The photo hook's answer for `ref` from `set` (the bytes stay the set's). NotFound when the set
// does not hold it (an earlier turn's photo: the engine renders its stub).
inline Status photoBytesFrom(const nimbus::orch::TurnImages* set, const std::string& ref, PhotoBytes& out) {
  out = PhotoBytes{};
  if (set)
    for (const nimbus::orch::TurnImage& img : set->items)
      if (img.bytes && img.len && photoPartRef(img) == ref) {
        out.bytes = img.bytes;
        out.len = img.len;
        out.mime = img.mime;
        return Status::success();
      }
  return Status::fail(nimbus::orch::tx::Err::NotFound, "plain::photoBytesFrom");
}

}  // namespace plain
}  // namespace agent

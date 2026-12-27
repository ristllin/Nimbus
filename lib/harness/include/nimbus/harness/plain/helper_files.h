#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace nimbus { namespace orch { namespace tx { class TxFiles; } } }

// plain/helper_files.h - what a start hands to a helper (a sub-agent of engine 2), lane E2-SUB1. The assistant names files;
// each is looked up as the person who asked, before anything is queued or paid: there, its kind by its content, its size, and
// whether the helper's provider and model take it. What cannot go starts nothing, and the answer says which file and why. What
// went is said too. Nothing here decides who may read a file (the host's `find` does) or talks to a provider.
namespace agent {
namespace plain {

inline constexpr size_t kHelperTaskMax = 32 * 1024;     // the task goes whole up to here; a longer one starts nothing
inline constexpr size_t kHelperTextsMax = 128 * 1024;   // the texts of one start, together
inline constexpr size_t kHelperMediaMax = 2 * 1024 * 1024;   // its photos and PDFs, together (a turn's photos: kTurnImageBytes)
// The typed part of a brief (date, skill, task, the chat's last messages, the files' names) is one string of the request's
// JSON document. ArduinoJson makes a string of 65,536 bytes or more null, and the wire refuses one over 60,000 (kJsonStrGuard),
// so the typed part stays under this. The files' own texts do not count: the string holds a mark in the place of each, and the
// bytes go into the finished request behind it (providers/helper_parts.h), so no string ever holds 128 KB.
inline constexpr size_t kHelperBriefMax = 58000;

// One file of a start.
struct HelperFile {
  enum class Kind : uint8_t { None, Text, Image, Pdf, Other };
  std::string name;          // as the assistant named it, then "project/name" as stored (a photo of the chat: "p<ref>")
  std::string path;          // the host's own (find)
  Kind kind = Kind::None;
  const char* mime = "";     // a picture's, by its first bytes
  size_t size = 0;           // of the file
  std::shared_ptr<uint8_t> bytes;   // once loaded, in the large memory: a photo or PDF as it is, a text as JSON writes it
  size_t len = 0;                   // of `bytes`
  bool media() const { return kind == Kind::Image || kind == Kind::Pdf; }
};

// The host's reads.
struct HelperFileIo {
  // The file f.name ("project/name", valid segments) when the person of `chatId` may read it: its size and path. False: none.
  std::function<bool(const std::string& chatId, HelperFile& f)> find;
  // The stored photo f.name ("p<ref>") when a message of this chat's conversation carries it. Null: none can be named so.
  std::function<bool(const std::string& chatId, HelperFile& f)> photo;
  // `want` bytes from `at` of a found file; false when they are not all there. One hold of the card for each call.
  std::function<bool(const HelperFile& f, size_t at, uint8_t* to, size_t want)> read;
};

// What the assistant asks for.
struct HelperAsk {
  const std::string& chatId;
  const std::string& task;
  const std::vector<std::string>& files;
};

// What a start gives its helper.
struct HelperStart {
  std::string cannot;   // why it cannot start ("" when it can): every reason, facts only
  std::vector<HelperFile> files;
  std::string skillId, skill;   // a saved skill and its whole text ("" when none is saved under that id)
  std::string chat;             // the block of the chat's last messages ("" when none goes)
  std::string runsOn;           // "anthropic/claude-haiku-5-5": where it would run now ("" when not known)
  unsigned nonce = 0;           // of the marks: one that no text of the brief holds (briefOf)
  // What stands in the request where the bytes of file `i` go. Closed by a colon: no mark begins another.
  std::string mark(size_t i) const { return "nfile:" + std::to_string(nonce) + ":" + std::to_string(i) + ":"; }
  bool media() const;           // a photo or a PDF goes along
};

// Looks up every file of `ask` (and reads its bytes into `s.files` when `load`), and says in `s.cannot` what cannot go to any
// helper. s.skill and s.chat are the caller's, set before: they share the brief's room.
void checkStart(const HelperFileIo& io, const HelperAsk& ask, bool load, HelperStart& s);

// Does a message of the conversation `key` carry the stored photo `name` ("p<ref>")? HelperFileIo::photo of both hosts.
bool photoInChat(nimbus::orch::tx::TxFiles& files, const std::string& key, const std::string& name, std::function<uint32_t()> nowMs);

// "the task, house/plan.md (text, 3200 bytes), skill surveyor, the chat's last messages": what the helper gets.
std::string gotText(const HelperStart& s);

// The typed part of a brief: `now` (one line, may be ""), the skill, the task, the chat, `end`, then a line and a mark for each
// text. Picks s.nonce.
std::string briefOf(HelperStart& s, const std::string& task, const std::string& now, const std::string& end);

// ---- which provider's helper takes a photo or a PDF ------------------------------------------------------------------------

// Why a helper on `provider` running `model` cannot get a file of a start. The model's sight is photo_sight.h's answer.
enum class NotTaken : uint8_t { None = 0, Blind = 1, Form = 2, NoPdf = 4, Beside = 8 };
struct Refused {
  std::string text;    // "chat-1/photo-1.jpg (image/jpeg, 148220 bytes) cannot go to zai/glm-5.3: that model sees no photos"
  uint8_t why = 0;     // every NotTaken of it
};
Refused notTakenBy(const std::string& provider, const std::string& model, const std::vector<HelperFile>& files);

// The files that no keyed provider's helper takes, `why` being every NotTaken met: the reason of a start that named no provider.
std::string takenByNone(const std::vector<HelperFile>& files, uint8_t why);

}  // namespace plain
}  // namespace agent

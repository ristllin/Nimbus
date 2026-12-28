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
inline constexpr size_t kPageFileMax = kHelperMediaMax;      // one file put in from a hosted instance's page (nimbusd http_control.h)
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
  const char* unlooked = nullptr;   // set by find and photo when they could not look for it: why (tool_results), in place of "no such file"
  bool outside = false;      // its words came from outside (the rule of read_file): a text goes inside the fence of such words
  size_t size = 0;           // of the file
  std::shared_ptr<uint8_t> bytes;   // once loaded, in the large memory: a photo or PDF as it is, a text as JSON writes it
  size_t len = 0;                   // of `bytes`
  bool media() const { return kind == Kind::Image || kind == Kind::Pdf; }
};

// The host's reads.
struct HelperFileIo {
  // The file f.name ("project/name", valid segments) when the person of `chatId` may read it: its size, its path, and `outside`
  // by its entry (its folder is looked at here). False: none.
  std::function<bool(const std::string& chatId, HelperFile& f)> find;
  // The stored photo f.name ("p<ref>") when a message of this chat's conversation carries it. Null: none can be named so.
  std::function<bool(const std::string& chatId, HelperFile& f)> photo;
  // `want` bytes from `at` of a found file; false when they are not all there. One hold of the card for each call.
  std::function<bool(const HelperFile& f, size_t at, uint8_t* to, size_t want)> read;
};

// What the skill or connector name of a start stands for (the assistant has one slot for both).
struct HelperNamed {
  enum class Is : uint8_t { Nothing, Skill, Connector, SkillWaits, SkillOwnTurns, Off, Waits, Here, NoSignIn, CallOnly };
  Is is = Is::Nothing;
  std::string at;       // Connector: the providers whose helper gets its tools, "openai,anthropic" ("" none)
  bool token = false;   // Connector: it has a token or a sign-in, which a Claude helper cannot use (CUM-519)
  bool goes() const { return is == Is::Skill || is == Is::Connector; }
};
// Why it cannot go along with any helper, "" when it can: "connector linear is switched off".
std::string namedCannot(const HelperNamed& n, const std::string& name);

// " on anthropic/claude-haiku-5-5 (asked for zai/glm-5.3)": what runs a helper ("provider/model"; "" gives ""), and the named
// ones when they are not those.
std::string runnerText(const char* lead, const std::string& runsOn, const std::string& askedProvider, const std::string& askedModel);

// What the assistant asks for.
struct HelperAsk {
  const std::string& chatId;
  const std::string& task;
  const std::vector<std::string>& files;
};

// What a start gives its helper.
struct HelperStart {
  std::string cannot;   // why it cannot start ("" when it can): every reason, facts only
  std::string closed;   // ...the park's words of a provider that would take it and is closed for now: the owner's account, so
                        // set in his chats alone, and kept out of `cannot`, which any chat may read
  std::string whyNot() const { return closed.empty() ? cannot : cannot + "; " + closed; }
  std::vector<HelperFile> files;
  std::string skillId, skill;   // a saved skill and its whole text ("" when none is saved under that id)
  HelperNamed named;            // what skillId stands for (Nothing when it names a provider's own tool, or is empty)
  std::string chat;             // the block of the chat's last messages ("" when none goes)
  std::string runsOn;           // "anthropic/claude-haiku-5-5": where it would run now ("" when not known)
  size_t textsAt = 0;           // where the files' texts begin in the brief: what an adapter adds of its own stands before them
  unsigned nonce = 0;           // of the marks: one that no text of the brief holds (briefOf)
  // What stands in the request where the bytes of file `i` go. Closed by a colon: no mark begins another.
  std::string mark(size_t i) const { return "nfile:" + std::to_string(nonce) + ":" + std::to_string(i) + ":"; }
  bool media() const;           // a photo or a PDF goes along
  bool picky() const { return media() || named.is == HelperNamed::Is::Connector; }   // not every provider can run it
};

// Looks up every file of `ask` (and reads its bytes into `s.files` when `load`), and says in `s.cannot` what cannot go to any
// helper, behind what stands there. s.skill and s.chat are the caller's, set before: they share the brief's room.
void checkStart(const HelperFileIo& io, const HelperAsk& ask, bool load, HelperStart& s);

// Does a message of the conversation `key` carry the stored photo `name` ("p<ref>")? HelperFileIo::photo of both hosts.
bool photoInChat(nimbus::orch::tx::TxFiles& files, const std::string& key, HelperFile& f, std::function<uint32_t()> nowMs);

// "the task, house/plan.md (text, 3200 bytes), skill surveyor, the chat's last messages": what the helper gets.
std::string gotText(const HelperStart& s);

// The typed part of a brief: `now` (one line, may be ""), the skill, the task, the chat, `end`, then a line and a mark for each
// text. Picks s.nonce, sets s.textsAt.
std::string briefOf(HelperStart& s, const std::string& task, const std::string& now, const std::string& end);

// ---- which provider's helper takes a photo, a PDF or a connector ------------------------------------------------------------------------

// Why a helper on `provider` running `model` cannot get a file of a start. The model's sight is photo_sight.h's answer.
enum class NotTaken : uint8_t { None = 0, Blind = 1, Form = 2, NoPdf = 4, Beside = 8, Token = 16, NotThere = 32 };
struct Refused {
  std::string text;    // "chat-1/photo-1.jpg (image/jpeg, 148220 bytes) cannot go to zai/glm-5.3: that model sees no photos"
  uint8_t why = 0;     // every NotTaken of it
};
Refused notTakenBy(const std::string& provider, const std::string& model, const HelperStart& s);

// What of a start no keyed provider's helper takes, `why` being every NotTaken met: the reason of one that named no provider.
std::string takenByNone(const HelperStart& s, uint8_t why);

}  // namespace plain
}  // namespace agent

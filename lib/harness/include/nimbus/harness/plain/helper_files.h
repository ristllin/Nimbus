#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// plain/helper_files.h - what a start hands to a helper (a sub-agent of engine 2), lane E2-SUB1. The assistant names files;
// each is looked up as the person who asked, before anything is queued or paid: there, its kind by its content, its size.
// What cannot go starts nothing, and the answer says which file and why. What went is said too. Nothing here decides who may
// read a file (the host's `find` does) or talks to a provider.
namespace agent {
namespace plain {

inline constexpr size_t kHelperTaskMax = 32 * 1024;    // the task goes whole up to here; a longer one starts nothing
inline constexpr size_t kHelperTextsMax = 24 * 1024;   // the texts of one start, together
inline constexpr size_t kHelperBriefMax = 58000;       // task, skill, chat and texts in the one string of the request

// One file of a start.
struct HelperFile {
  enum class Kind : uint8_t { None, Text, Image, Pdf, Other };
  std::string name;          // as the assistant named it, then "project/name" as stored
  std::string path;          // the host's own (find)
  Kind kind = Kind::None;
  const char* mime = "";     // a picture's, by its first bytes
  size_t size = 0;
  std::shared_ptr<uint8_t> bytes;   // the whole file, in the large memory, once loaded
};

// The host's two reads.
struct HelperFileIo {
  // The file f.name ("project/name", valid segments) when the person of `chatId` may read it: its size and path. False: none.
  std::function<bool(const std::string& chatId, HelperFile& f)> find;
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
};

// Looks up every file of `ask` (and reads its bytes into `s.files` when `load`), and says in `s.cannot` what cannot go.
// s.skill and s.chat are the caller's, set before: they share the brief's room.
void checkStart(const HelperFileIo& io, const HelperAsk& ask, bool load, HelperStart& s);

// "the task, house/plan.md (text, 3200 bytes), skill surveyor, the chat's last messages": what the helper gets.
std::string gotText(const HelperStart& s);

// The brief of a start: `now` (one line, may be ""), the skill, the task and the chat, as one text; then, by appendTexts, its files.
std::string briefOf(const HelperStart& s, const std::string& task, const std::string& now);
void appendTexts(const HelperStart& s, std::string& brief);

}  // namespace plain
}  // namespace agent

#pragma once
// plain/image_tool.h - image_generate's words and rules, one copy for the device and a hosted Nimbus (lane E2-ABL1,
// design v6.5.0 B11): the description and schema, what a stored picture is called, the result and the refusals. The
// paid call and the store are the caller's (Deps::make). The literals in namespace tool_descriptions and tool_results
// are model text, catalogued by tools/release_gate/gen_model_text_catalog.py (coverage/PROMPT-CHANGES.md).
#include <ArduinoJson.h>

#include <cstring>
#include <functional>
#include <memory>
#include <string>

#include "nimbus/harness/plain/ability_gate.h"
#include "nimbus/orch/file_aids.h"       // detail::join
#include "nimbus/orch/path_rules.h"      // storePathFor, pathRuleFor
#include "nimbus/orch/place_words.h"     // thePage
#include "nimbus/orch/spend_ceiling.h"   // paidCallAllowed
#include "nimbus/orch/tool_registry.h"

namespace agent {
namespace plain {
namespace image_tool {

namespace orch = nimbus::orch;

namespace tool_descriptions {
inline constexpr char kDescription[] =
    "Make a picture from a text prompt and store it; path (project/name), size, quality and model are optional (high "
    "quality costs about four times the usual), describe true also says what it shows. Returns the stored path.";
inline constexpr char kSchema[] =
    R"({"type":"object","properties":{"prompt":{"type":"string"},"path":{"type":"string"},"size":{"type":"string"},"quality":{"type":"string","enum":["low","medium","high"]},"model":{"type":"string"},"describe":{"type":"boolean"}},"required":["prompt"]})";
}  // namespace tool_descriptions

namespace tool_results {
inline constexpr char kProject[] = "images";   // where a picture without a path goes
inline constexpr char kStem[] = "image";       // and its name when the prompt gives none
inline constexpr char kNotAPath[] = " is not a path (project/name)";
inline constexpr char kReadOnly[] = " is read-only here";
inline constexpr char kSaved[] = "saved ";
inline constexpr char kBytes[] = " bytes, ";   // and the size and the model it was made with (E2-SAY1)
inline constexpr char kToSend[] = "\nNot sent yet: its path works with send, kind photo.";
inline constexpr char kInFiles[] = "\nIt is in the Files list on ";
inline constexpr char kShown[] = "\nIt shows in this chat with the answer.";
inline constexpr char kNotMade[] = "no picture made: ";
// The reasons after it.
inline constexpr char kNoPrompt[] = "prompt is empty";
inline constexpr char kNoPicture[] = "the answer held no picture";
inline constexpr char kNoAnswer[] = "no answer in time";
inline constexpr char kTooLarge[] = "it is larger than 3 MB";
inline constexpr char kNotStored[] = "it was made, but could not be stored";
inline constexpr char kBusy[] = "the device is busy";
inline constexpr char kNoConnection[] = "no connection";
inline constexpr char kRefused[] = "HTTP ";   // and the status
inline constexpr char kTurnOnly[] = "only during a turn";
inline constexpr char kNoCard[] = "no memory card is answering";
inline constexpr char kNoRoom[] = "there is no room for more pictures (the owner can delete some under Library > Files)";
}  // namespace tool_results

// One call as asked.
struct Ask {
  std::string prompt, project, name, size, quality, model;   // project and name: "" without a path
  bool describe = false;
};
// How the person gets the picture: by `send`, on the page, or drawn into this chat by itself.
enum class Reach { Send, Files, Here };
struct Made {
  bool ok = false;
  std::string path;       // project/name, as stored
  size_t bytes = 0;
  std::string as;         // "1536x1024, gpt-image-2": what was asked of the service
  std::string shows;      // what it shows, when that was asked for
  Reach reach = Reach::Files;
  std::string why;        // !ok: one of the reasons above, or the service's own
  bool account = false;   // !ok: `why` states the owner's account (a key, a credit, a limit)
};

inline bool readAsk(ArduinoJson::JsonObjectConst a, Ask& out, std::string& err) {
  const auto str = [a](const char* k) { return std::string(a[k] | ""); };
  out.prompt = str("prompt");
  out.size = str("size");
  out.quality = str("quality");
  out.model = str("model");
  out.describe = a["describe"] | false;
  if (out.prompt.empty()) return (err = std::string(tool_results::kNotMade) + tool_results::kNoPrompt).empty();
  const std::string path = str("path");
  if (path.empty()) return true;
  const orch::StorePath sp = orch::storePathFor(path);
  if (!sp.ok()) return (err = path + tool_results::kNotAPath).empty();
  if (!orch::pathRuleFor(sp.project, sp.name).writable) return (err = sp.str() + tool_results::kReadOnly).empty();
  out.project = sp.project;
  out.name = sp.name;
  return true;
}

// The name without a picture's ending.
inline std::string withoutExt(std::string name) {
  for (const char* ext : {".png", ".jpg", ".jpeg", ".webp"}) {
    const size_t n = std::strlen(ext);
    if (name.size() < n || name.compare(name.size() - n, n, ext)) continue;
    name.resize(name.size() - n);
    break;
  }
  return name;
}

// The stored name without its ending: the asked name, else the prompt; letters, digits and single hyphens, at most 40.
inline char nameChar(char c) {   // a small letter or a digit, '-' for a gap, 0 for anything else
  if (c >= 'A' && c <= 'Z') return char(c + 32);
  if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) return c;
  return c == ' ' || c == '-' || c == '_' ? '-' : 0;
}
inline std::string fileStem(const std::string& name, const std::string& prompt) {
  const std::string asked = withoutExt(name);
  std::string safe;
  for (const char raw : asked.empty() ? prompt : asked) {
    if (safe.size() >= 40) break;
    const char c = nameChar(raw);
    if (c && (c != '-' || (!safe.empty() && safe.back() != '-'))) safe += c;
  }
  while (!safe.empty() && safe.back() == '-') safe.pop_back();
  return safe.empty() ? std::string(tool_results::kStem) : safe;
}

// Its ending follows the bytes (orch::sniffImageMime), never the wish: a file named .png that holds a JPEG is refused
// by the store and shown broken by a browser. "" = no picture.
inline const char* fileExt(const char* mime) {
  if (!std::strcmp(mime, "image/jpeg")) return ".jpg";
  if (!std::strcmp(mime, "image/png")) return ".png";
  if (!std::strcmp(mime, "image/webp")) return ".webp";
  return "";
}

// The n-th try at a free name: cat.jpg, cat-1.jpg, ... (the store replaces a file of the same name).
inline std::string fileName(const std::string& stem, unsigned n, const char* mime) {
  return stem + (n ? "-" + std::to_string(n) : std::string()) + fileExt(mime);
}

inline std::string savedLine(const Made& m) {
  namespace tr = tool_results;
  using orch::aids::detail::Num;
  using Text = std::string_view;
  const bool files = m.reach == Reach::Files;
  return orch::aids::detail::join({tr::kSaved, m.path, " (", Num(m.bytes), tr::kBytes, m.as, ")", m.shows.empty() ? Text() : Text("\n"),
                                   m.shows, files ? tr::kInFiles : m.reach == Reach::Send ? tr::kToSend : tr::kShown,
                                   files ? Text(orch::thePage()) : Text(), files ? Text(".") : Text()});
}

struct Deps {
  std::function<orch::AbilityState()> state;   // whether pictures can be made now
  // The paid call and the store, for a call that may run. Runs outside the store's lock: it can take two minutes.
  std::function<Made(const Ask&, const orch::Principal&)> make;
};

// The ask on the heap, the words before and after in frames of their own: the device makes the picture, and describes
// it, deep in a turn.
__attribute__((noinline)) inline std::unique_ptr<Ask> askOf(ArduinoJson::JsonObjectConst a, orch::ToolResult& no) {
  std::unique_ptr<Ask> ask(new Ask);
  std::string err;
  if (!readAsk(a, *ask, err)) return no = orch::ToolResult::fail(err), nullptr;
  if (orch::paidCallAllowed(orch::SpendSeam::ImageGen)) return ask;
  return no = orch::ToolResult::failAccount(std::string(tool_results::kNotMade) + orch::kSpendFrozenError), nullptr;
}

__attribute__((noinline)) inline orch::ToolResult answerOf(const Made& m) {
  if (m.ok) return orch::ToolResult::ok(savedLine(m));
  const std::string why = orch::aids::detail::join({tool_results::kNotMade, m.why});
  return m.account ? orch::ToolResult::failAccount(why) : orch::ToolResult::fail(why);
}

inline orch::ToolResult call(const Deps& d, ArduinoJson::JsonObjectConst a, const orch::Principal& who) {
  orch::ToolResult no;
  const std::unique_ptr<Ask> ask = askOf(a, no);
  return ask ? answerOf(d.make(*ask, who)) : no;
}

// image_generate on `reg`: listed (behind more, group media) while the ability can be used. The name is a literal: the
// class, access-rule and taint tests read registrations from the source.
inline void registerImageTool(orch::ToolRegistry& reg, const Deps& d) {
  if (!d.make) return;
  reg.add(
      "image_generate", tool_descriptions::kDescription,
      [d](ArduinoJson::JsonObjectConst a, const orch::Principal& who) { return call(d, a, who); }, tool_descriptions::kSchema);
  gateByAbility(reg, "image_generate", d.state, texts::tool_results::kImageNoKey);
}

}  // namespace image_tool
}  // namespace plain
}  // namespace agent

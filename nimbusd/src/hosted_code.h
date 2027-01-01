#pragma once
#include <ArduinoJson.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "engine2_parity.h"   // hostedFindFile
#include "hosted_abilities.h"   // CodeOffer
#include "hosted_image.h"   // kFilesMax, kPictureMax
#include "hosted_names.h"
#include "hosted_paid.h"
#include "nimbus/cloud/relay_codec.h"   // b64Decode
#include "nimbus/harness/http.h"        // base64Len, detail::b64At
#include "nimbus/harness/plain/ability_gate.h"
#include "nimbus/orch/path_rules.h"
#include "nimbus/orch/place_words.h"     // thePage
#include "nimbus/orch/router_refusals.h"   // readRouterAnswer
#include "nimbus/orch/seam_meter.h"
#include "nimbus/orch/spend_ceiling.h"   // paidCallAllowed
#include "nimbus/orch/turn_images.h"     // sniffImageMime
#include "posix_files.h"
#include "posix_fs.h"

// hosted_code - Python in a sandbox, for a hosted instance with a Cumulo key (lane E2-HAB1). Cumulo sells the run
// (POST /router/cumulo/v1/code/run): it starts a fresh sandbox without internet, and deletes it after the run. Here stand
// the request and what an answer means (HostedCode), and the tool run_code over it: the person's files that go in, and
// where the files that come back are stored. Reading a PDF (hosted_docs.h) is a run too. Engine thread only: a run holds it
// for up to the code's own limit and 35 seconds.
namespace nimbusd {

namespace code_tool {

namespace tool_descriptions {
// The packages are the sandbox's; docs-internal/runbooks/code-runs.md of Cumulo has the check.
inline constexpr char kRunCode[] =
    "Run Python in a fresh sandbox without internet: charts (matplotlib), tables (pandas), Word, Excel, PowerPoint and PDF "
    "files (docx, openpyxl, pptx, reportlab, pypdf), pictures (PIL), zip files. files: up to 10 stored paths "
    "(project/name), 2.9 MB together; the code finds each under its name in its working folder. Every file the code leaves "
    "there is stored under Files, 8 MB each at most. time_limit_s: 1 to 60, else 30. Returns what it printed and the stored "
    "paths.";
inline constexpr char kSchema[] =
    R"({"type":"object","properties":{"code":{"type":"string"},"files":{"type":"array","items":{"type":"string"}},"time_limit_s":{"type":"integer"}},"required":["code"]})";
}  // namespace tool_descriptions

namespace tool_results {
// Why run_code is not there now, for a call by name, never in a chat that is not the owner's.
inline constexpr char kNoKey[] = "code can't be run here: no Cumulo key (the owner can add one under Assistant > Models)";
inline constexpr char kOff[] = "code runs are off (the owner can turn them on under Assistant > Abilities)";
inline constexpr char kNotOffered[] = "Cumulo doesn't offer code runs for this key yet";
inline constexpr char kNotSaid[] = "not open yet: Cumulo has not said yet what this key may do";
// The start of every refusal.
inline constexpr char kNotRun[] = "not run: ";
inline constexpr char kNoCode[] = "code is empty";
inline constexpr char kCodeLong[] = "the code is longer than 100,000 bytes";
inline constexpr char kFilesWrong[] = "files is a list of at most 10 paths (project/name)";
inline constexpr char kNoFile[] = "no file ";
inline constexpr char kFilesLarge[] = "the files are larger than 2.9 MB together";
inline constexpr char kLimitWrong[] = "time_limit_s is a whole number from 1 to 60";
inline constexpr char kNoConnection[] = "no connection";
inline constexpr char kNotStarted[] = "the sandbox did not start in time; nothing was charged";
inline constexpr char kNoAnswer[] = "no answer came back; it may have run, and may have been charged";
inline constexpr char kUnread[] = "the answer could not be read; the run was charged";
inline constexpr char kBusy[] = "too many runs now, this account's own or those of all customers together; nothing was charged";
inline constexpr char kRefused[] = "HTTP ";   // and the status
// What a run came to.
inline constexpr char kRan[] = "ran to its end";
inline constexpr char kExit[] = "ended with exit code ";
inline constexpr char kTimedOut[] = "stopped at its time limit of ";
inline constexpr char kNoResult[] = "ended without a result; it counts as a run";
inline constexpr char kPrinted[] = "\nprinted:\n";
inline constexpr char kErrors[] = "\nerrors:\n";
inline constexpr char kPrintedNothing[] = "\nprinted nothing";
inline constexpr char kCut[] = "\n(cut: the first 20,000 bytes of what it printed, the last 20,000 of its errors)";
inline constexpr char kIsThereAs[] = " is in its folder as ";
inline constexpr char kSaved[] = "\nsaved ";
inline constexpr char kBytes[] = " bytes)";
inline constexpr char kNamed[] = ", named ";   // as the code named it, where Files cannot keep that name
inline constexpr char kByCode[] = " by the code";
inline constexpr char kNotSaved[] = "\nnot saved: ";
inline constexpr char kFull[] = "Files has no room left for what it makes: 48 MB is the most it keeps of pictures and made files";
inline constexpr char kLeftOut[] = "\nleft out, past 10 files or 10 MB: ";
// How the person gets what was saved.
inline constexpr char kToSend[] = "\nNot sent yet: each path works with send, kind file (or photo, for a picture).";
inline constexpr char kInFiles[] = "\nSaved files are in the Files list on ";
inline constexpr char kShown[] = "\nThe pictures show in this chat with the answer.";
// The folders. The page draws the pictures of images/ in the chat.
inline constexpr char kPictures[] = "images";
inline constexpr char kDocuments[] = "documents";
}  // namespace tool_results

inline const char* line(nimbus::orch::AbilityState s) {
  if (s == nimbus::orch::AbilityState::Off) return tool_results::kOff;
  if (s == nimbus::orch::AbilityState::NotRead) return tool_results::kNotSaid;
  return agent::plain::abilityLine(s, tool_results::kNoKey, tool_results::kNotOffered);
}

}  // namespace code_tool

struct CodeFile {
  std::string name, bytes;
};
struct CodeAsk {
  static constexpr size_t kCodeMax = 100000, kFilesMax = 10, kFileBytesMax = 2900000;
  static constexpr uint32_t kLimitS = 30, kLimitMaxS = 60;
  std::string code;
  std::vector<CodeFile> files;
  uint32_t limitS = kLimitS;
};
struct CodeRan {
  bool ok = false;        // it ran, whatever came of it
  std::string why;        // !ok
  bool account = false;   // !ok: `why` states the owner's account
  bool ended = true;      // the code ended by itself: `exit` is its own. Else its time was up, or the sandbox left no result
  int exit = 0;
  bool timedOut = false, cut = false;
  std::string out, err;
  std::vector<CodeFile> files;
  std::vector<std::string> leftOut;
};

// One run.
struct HostedCode {
  // Beside the code's own limit: the sandbox starts, takes the files in and gives them back. Cumulo gives an answer up
  // after 92 seconds, and its edge after 100.
  static constexpr uint32_t kAroundMs = 35000, kMostMs = 97000;
  static constexpr size_t kAnswerMax = 16u * 1024 * 1024;   // 10 MB of files as base64, and what was printed

  PaidDoor door;
  CodeOffer offer;
  std::function<void()> gone;   // Cumulo does not run code for this key any more: closed until its next list

  CodeRan run(const CodeAsk& ask) const {
    namespace tr = code_tool::tool_results;
    CodeRan r;
    PaidPost post;
    post.contentType = "application/json";
    post.body = body(ask);
    post.timeoutMs = std::min(ask.limitS * 1000 + kAroundMs, kMostMs);
    post.maxBytes = kAnswerMax;
    const PaidAnswer a = postPaid(door, offer.route, nimbus::orch::PaidSeam::Chat, std::move(post));
    switch (a.end) {
      case PaidAnswer::End::Parked: return no(r, a.parked, a.account);
      case PaidAnswer::End::NotSent: return no(r, tr::kNoConnection);
      case PaidAnswer::End::NoAnswer: return meter(), no(r, tr::kNoAnswer);   // it may have run and been billed
      case PaidAnswer::End::TimedOut: return no(r, tr::kNotStarted);
      case PaidAnswer::End::Refused: return refused(r, a);
      case PaidAnswer::End::Answered: break;
    }
    meter();   // a run is paid for whatever its code did
    return read(a.resp, r) ? r : no(r, tr::kUnread);
  }

 private:
  static CodeRan& no(CodeRan& r, const std::string& why, bool account = false) {
    r.ok = false;
    r.why = why;
    r.account = account;
    std::fprintf(stderr, "[nimbusd] code run: %s\n", why.c_str());
    return r;
  }
  // By status and code, never by words: 429 is a limit of the runs alone and ends by itself; 403 and 404 say that this key
  // has no runs, which the list will say too.
  CodeRan& refused(CodeRan& r, const PaidAnswer& a) const {
    namespace tr = code_tool::tool_results;
    const int st = a.tried.status;
    if (st == 429 && !a.paused) return no(r, tr::kBusy);
    if ((st == 404 || a.tried.code == "native_tool_not_metered") && gone) gone();
    if (!a.credit.empty()) return no(r, a.credit, a.account);   // E2-DAY1
    const bool cumulos = !nimbus::orch::readRouterAnswer(a.resp.body).reason.empty();
    const std::string said = cumulos ? agent::plain::texts::tool_results::kCumuloRefused : tr::kRefused + std::to_string(st);
    return no(r, said + (a.tried.code.empty() ? "" : " (" + a.tried.code + ")"), a.account);
  }
  void meter() const {
    namespace o = nimbus::orch;
    const uint64_t credits = offer.route.charged ? uint64_t(offer.route.credits) * o::kCreditMicro : 0;
    o::meterSeamMicro(o::SpendSeam::Sub, o::whoSlug(offer.route.who), std::max<uint64_t>(credits, offer.route.unitMicroUsd));
    o::meterCall(o::whoSlug(offer.route.who));
  }
  static std::string base64(const std::string& bytes) {
    std::string out(agent::base64Len(bytes.size()), '\0');
    for (size_t i = 0; i < out.size(); ++i)
      out[i] = agent::detail::b64At(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), i);
    return out;
  }
  static std::string body(const CodeAsk& ask) {
    JsonDocument d;
    d["language"] = "python";
    d["code"] = ask.code;
    d["time_limit_s"] = ask.limitS;
    for (const CodeFile& f : ask.files) {
      JsonObject o = d["files"].add<JsonObject>();
      o["name"] = f.name;
      o["base64"] = base64(f.bytes);
    }
    std::string out;
    serializeJson(d, out);
    return out;
  }
  static bool read(const agent::HttpResponse& resp, CodeRan& r) {
    JsonDocument d;
    if (resp.tooLong || deserializeJson(d, resp.body) || !d["stdout"].is<const char*>()) return false;
    r.timedOut = d["timed_out"] | false;
    r.ended = d["exit"].is<int>() && !r.timedOut;
    r.exit = d["exit"] | 1;
    r.out = d["stdout"] | "";
    r.err = d["stderr"] | "";
    r.cut = d["cut"] | false;
    for (JsonObjectConst f : d["files"].as<JsonArrayConst>()) {
      CodeFile file;
      file.name = f["name"] | "";
      const ArduinoJson::JsonString b = f["base64"].as<ArduinoJson::JsonString>();
      if (!nimbus::cloud::b64Decode(b.c_str() ? b.c_str() : "", b.size(), file.bytes)) return false;
      r.files.push_back(std::move(file));
    }
    for (JsonObjectConst f : d["left_out"].as<JsonArrayConst>())
      r.leftOut.push_back(std::string(f["name"] | "") + " (" + std::to_string(f["bytes"] | 0ull) + code_tool::tool_results::kBytes);
    return r.ok = true;
  }
};

// The tool run_code: the person's files in, what comes back stored as his.
struct CodeToolDeps {
  PosixFiles* files = nullptr;
  std::function<nimbus::orch::AbilityState()> state;
  std::function<CodeRan(const CodeAsk&)> run;
  std::function<bool(const nimbus::orch::Principal&, size_t bytes, std::string& err)> roomFor;   // null: always
  std::function<bool()> sends;                          // this chat gets a file by send; null: no
  std::function<bool(const std::string& path)> shows;   // the web chat draws this stored picture with the answer
};

class CodeTool {
 public:
  using Args = ArduinoJson::JsonObjectConst;
  CodeTool(const CodeToolDeps& d, const nimbus::orch::Principal& who) : d_(d), who_(who) {}

  nimbus::orch::ToolResult call(Args a) {
    namespace o = nimbus::orch;
    namespace tr = code_tool::tool_results;
    CodeAsk ask;
    std::string why;
    if (!readAsk(a, ask, why) || !room(why)) return o::ToolResult::fail(tr::kNotRun + why);
    if (!o::paidCallAllowed(o::SpendSeam::Sub)) return o::ToolResult::failAccount(std::string(tr::kNotRun) + o::kSpendFrozenError);
    const CodeRan r = d_.run(ask);
    if (!r.ok) return r.account ? o::ToolResult::failAccount(tr::kNotRun + r.why) : o::ToolResult::fail(tr::kNotRun + r.why);
    const std::string text = came(ask, r);
    return r.exit == 0 || saved_ ? o::ToolResult::ok(text) : o::ToolResult::fail(text);
  }

 private:
  // Asked before a run is paid, as for a picture: what it makes must find a place.
  static constexpr size_t kMemberRoom = 256 * 1024;
  bool room(std::string& why) const {
    if (d_.files->totalBytes() + HostedImage::kPictureMax > HostedImage::kFilesMax) return (why = code_tool::tool_results::kFull).empty();
    return !d_.roomFor || d_.roomFor(who_, kMemberRoom, why);
  }
  bool readAsk(Args a, CodeAsk& ask, std::string& why) {
    namespace tr = code_tool::tool_results;
    ask.code = a["code"] | "";
    if (ask.code.empty()) return (why = tr::kNoCode).empty();
    if (ask.code.size() > CodeAsk::kCodeMax) return (why = tr::kCodeLong).empty();
    if (!a["time_limit_s"].isNull()) {
      const long n = a["time_limit_s"] | 0L;
      if (n < 1 || n > long(CodeAsk::kLimitMaxS)) return (why = tr::kLimitWrong).empty();
      ask.limitS = uint32_t(n);
    }
    const JsonVariantConst files = a["files"];
    if (!files.isNull() && (!files.is<JsonArrayConst>() || files.size() > CodeAsk::kFilesMax)) return (why = tr::kFilesWrong).empty();
    size_t bytes = 0;
    for (JsonVariantConst f : files.as<JsonArrayConst>())
      if (!takeFile(f | "", ask, bytes, why)) return false;
    return true;
  }
  // By the person's own read rule (read_file's). Each file keeps its name; a second one of that name gets its folder before it.
  bool takeFile(const std::string& path, CodeAsk& ask, size_t& bytes, std::string& why) {
    namespace tr = code_tool::tool_results;
    const nimbus::orch::StorePath sp = nimbus::orch::storePathFor(path);
    agent::plain::HelperFile f;
    f.name = sp.str();
    if (!sp.ok() || !hostedFindFile(*d_.files, who_, f)) return (why = tr::kNoFile + path).empty();
    outside_ = outside_ || f.outside || nimbus::orch::othersFolder(sp.project);
    bytes += f.size;
    if (bytes > CodeAsk::kFileBytesMax) return (why = tr::kFilesLarge).empty();
    CodeFile file;
    if (!fsutil::readFile(f.path, file.bytes)) return (why = tr::kNoFile + path).empty();
    const size_t slash = f.name.find('/');
    file.name = f.name.substr(slash + 1);
    for (const CodeFile& had : ask.files)
      if (had.name == file.name) {
        file.name = f.name.substr(0, slash) + "-" + file.name;
        renamed_ += "\n" + f.name + tr::kIsThereAs + file.name;
        break;
      }
    ask.files.push_back(std::move(file));
    return true;
  }

  static std::string ended(const CodeAsk& ask, const CodeRan& r) {
    namespace tr = code_tool::tool_results;
    if (r.timedOut) return tr::kTimedOut + std::to_string(ask.limitS) + " s";
    if (!r.ended) return tr::kNoResult;
    return r.exit ? tr::kExit + std::to_string(r.exit) : std::string(tr::kRan);
  }
  static std::string printed(const CodeRan& r) {
    namespace tr = code_tool::tool_results;
    std::string t;
    if (!r.out.empty()) t += tr::kPrinted + r.out;
    if (!r.err.empty()) t += tr::kErrors + r.err;
    return (t.empty() ? tr::kPrintedNothing : t) + (r.cut ? tr::kCut : "");
  }
  std::string came(const CodeAsk& ask, const CodeRan& r) {
    namespace tr = code_tool::tool_results;
    std::string t = ended(ask, r) + renamed_ + printed(r);
    bool shown = false;
    for (const CodeFile& f : r.files) t += store(f, shown);
    std::string left;
    for (const std::string& n : r.leftOut) left += (left.empty() ? "" : ", ") + oneLine(n);
    if (!left.empty()) t += tr::kLeftOut + left;
    if (!saved_) return t;
    if (d_.sends && d_.sends()) return t + tr::kToSend;
    return t + (shown ? tr::kShown : "") + tr::kInFiles + nimbus::orch::thePage() + ".";
  }

  // One file into the store: a picture into images/, any other into documents/, never over another one.
  std::string store(const CodeFile& f, bool& shown) {
    namespace tr = code_tool::tool_results;
    const bool picture = *nimbus::orch::sniffImageMime(reinterpret_cast<const uint8_t*>(f.bytes.data()), f.bytes.size()) != '\0' &&
                         nimbus::orch::fileKindForName(f.name) == nimbus::orch::FileKind::Image;
    const std::string project = picture ? tr::kPictures : tr::kDocuments;
    const std::string name = nameFor(project, f.name);
    const PosixFiles::Origin others;   // the words of somebody else went in: a later read of this file says so
    std::string err = tr::kFull;
    if (d_.files->totalBytes() + f.bytes.size() > HostedImage::kFilesMax || (d_.roomFor && !d_.roomFor(who_, f.bytes.size(), err)) ||
        !d_.files->put(project, name, f.bytes, err, who_.ns, outside_ ? &others : nullptr))
      return tr::kNotSaved + oneLine(f.name) + " (" + err + ")";
    ++saved_;
    const std::string path = project + "/" + name;
    if (picture && d_.shows && d_.shows(path)) shown = true;
    const bool kept = nimbus::orch::validSegmentFor(f.name, nimbus::orch::kStoreNameMax) == f.name;
    return tr::kSaved + path + " (" + std::to_string(f.bytes.size()) + tr::kBytes + (kept ? "" : tr::kNamed + oneLine(f.name) + tr::kByCode);
  }
  static std::string oneLine(std::string name) {
    for (char& c : name)
      if (uint8_t(c) < ' ') c = ' ';
    return name;
  }
  // Another person's file always gets signs of its own, so that no name tells him what the owner keeps.
  std::string nameFor(const std::string& project, const std::string& asked) const {
    std::string name = keptName(asked, "file");
    if (!who_.owner) {
      const std::string end = endingOf(name);
      name = nimbus::orch::ownName(name.substr(0, name.size() - end.size()), std::random_device{}()) + end;
    }
    return freeName(*d_.files, project, name, who_.owner);
  }

  const CodeToolDeps& d_;
  const nimbus::orch::Principal& who_;
  std::string renamed_;
  size_t saved_ = 0;
  bool outside_ = false;
};

// run_code on `reg`, behind more (group code), while a run can be bought.
inline void registerRunCode(nimbus::orch::ToolRegistry& reg, CodeToolDeps deps) {
  if (!deps.run || !deps.files || !deps.state) return;
  const auto d = std::make_shared<const CodeToolDeps>(std::move(deps));
  reg.add(
      "run_code", code_tool::tool_descriptions::kRunCode,
      [d](ArduinoJson::JsonObjectConst a, const nimbus::orch::Principal& who) { return CodeTool(*d, who).call(a); },
      code_tool::tool_descriptions::kSchema);
  reg.setGate("run_code", [d] { return d->state() == nimbus::orch::AbilityState::Ok; }, code_tool::tool_results::kNoKey,
              nimbus::orch::kToolCodeAccount);
  reg.setGateLine("run_code", [d] { return std::string(code_tool::line(d->state())); });
}

}  // namespace nimbusd

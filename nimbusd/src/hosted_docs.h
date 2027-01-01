#pragma once
#include <ArduinoJson.h>

#include <functional>
#include <list>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

#include "engine2_parity.h"   // hostedFindFile
#include "hosted_code.h"      // CodeAsk, CodeRan
#include "nimbus/orch/doc_text.h"
#include "nimbus/orch/file_search.h"   // namesPdf
#include "nimbus/orch/file_tools.h"
#include "nimbus/orch/path_rules.h"
#include "nimbus/orch/unattended_policy.h"
#include "posix_files.h"
#include "posix_fs.h"

// hosted_docs - read_file on a Word, Excel, PowerPoint or PDF file (lane E2-HAB1). The words come out here
// (nimbus/orch/doc_text.h) or, for a PDF, in Cumulo's sandbox, a paid run; then the library's own read_file pages through
// them (offset, limit, tail) as through any text file. They are kept in memory for the next reads, never on the volume: a
// copy there would outlive the file it came from. Where no run may be bought now, the answer says why. Engine thread only,
// as a run is.
namespace nimbusd {

namespace doc_read {
namespace tool_results {
// After the first line of a page, "documents/plan.docx size=5120 lines=80 ...": what those numbers count.
inline constexpr char kTextOf[] = " (the text of this file)";
inline constexpr char kCut[] = " (the text of this file; more than 4 MB of it is not shown)";
inline constexpr char kPdfCut[] = " (the text of this file; its last pages are not in it, the run that takes it out ended early)";
// Why there is no text.
inline constexpr char kLocked[] = ": locked with a password, or an older format (.doc, .xls, .ppt) under a new name; no text to read";
inline constexpr char kNoWords[] = ": no text in it; pictures and charts are not read here";
inline constexpr char kDamaged[] = ": damaged, or not the kind of file its name says; no text to read";
inline constexpr char kTooLarge[] = ": too large to unpack here";
inline constexpr char kUnsafe[] = ": not read, it carries definitions that a document of this kind never needs";
inline constexpr char kPdfLarge[] = ": a PDF over 2.9 MB can't be read here";
inline constexpr char kPdfLocked[] = ": locked with a password, or protected in a way that is not opened here; no text to read";
inline constexpr char kPdfNoText[] =
    ": no text in this PDF, its pages are pictures (a scan); a sub-agent given the file (agent_start, files) can look at them";
// Why it is not read now: no run was bought, or one that says nothing about the file itself.
inline constexpr char kPdfClosed[] = ": a PDF, not read here: ";       // and why
inline constexpr char kPdfClosedOthers[] = ": a PDF, not read here now";   // in a chat that is not the owner's
inline constexpr char kPdfHelper[] = "; a sub-agent given the file (agent_start, files) can read it, at its own cost";
inline constexpr char kPdfNotRead[] = ": not read: ";   // and why the run failed
inline constexpr char kPdfLate[] = "no page of it was done after 50 s";
inline constexpr char kPdfNoResult[] = "the sandbox ended without a result (out of memory, of disk or of time)";
inline constexpr char kPdfBroke[] = "the program that takes its text out failed, exit code ";
inline constexpr char kPdfAgain[] = "; the file itself may be whole. Another read is another run, at its price";
}  // namespace tool_results
}  // namespace doc_read

// The words of one document as a file of their own, for the library's read_file. It belongs to the one who reads it: whether
// he may read the document was asked before (hostedFindFile).
class DocView : public nimbus::orch::FileToolsIo {
 public:
  static constexpr char kProject[] = "document", kName[] = "its-text.txt";
  DocView(const std::string& text, const std::string& ns) : text_(text) {
    nimbus::orch::FileEntry e;
    e.project = kProject;
    e.name = kName;
    e.bytes = uint32_t(text.size());
    e.owner = ns.c_str();
    std::string err;
    store_.add(e, err);
  }
  bool locked(const std::function<void()>& fn) override { return fn(), true; }
  nimbus::orch::FileStore& index() override { return store_; }
  bool readAt(const std::string&, const std::string&, uint64_t offset, size_t len, std::string& out) override {
    out = text_.substr(size_t(std::min<uint64_t>(offset, text_.size())), len);
    return true;
  }
  bool append(const std::string&, const std::string&, std::string_view) override { return false; }
  bool partWrite(const std::string&, const std::string&, std::string_view, bool) override { return false; }
  bool partSwap(const std::string&, const std::string&) override { return false; }
  void partDiscard(const std::string&, const std::string&) override {}
  bool persistIndex() override { return false; }
  uint32_t now() override { return 0; }

 private:
  const std::string& text_;
  nimbus::orch::FileStore store_;
};

// Why no run for a PDF may be bought now; `why` is "" when one may.
struct PdfClosed {
  std::string why;
  bool account = false;   // it states the owner's account
  bool helper = false;    // a helper could still read the file
};
// `state`: of code runs. `fire`: the class of a turn that nobody wrote. A run is paid work whatever tool asks for it, so it
// falls under the rule of run_code there (nimbus/orch/unattended_policy.h), though read_file itself only reads.
inline PdfClosed pdfClosed(nimbus::orch::AbilityState state, const nimbus::orch::UnattendedFacts& fire) {
  using nimbus::orch::AbilityState;
  if (!nimbus::orch::paidCallAllowed(nimbus::orch::SpendSeam::Sub)) return {nimbus::orch::kSpendFrozenError, true, false};
  if (state != AbilityState::Ok) return {code_tool::line(state), true, state != AbilityState::Paused};
  return {nimbus::orch::unattendedRefusal(fire, "run_code", ArduinoJson::JsonObjectConst()), false, false};
}

class HostedDocs {
 public:
  using Args = ArduinoJson::JsonObjectConst;
  std::function<CodeRan(const CodeAsk&)> run;   // one run in the sandbox; null: this host has none
  std::function<PdfClosed()> closed;

  // read_file's call when it names such a document that this person may read: its answer in `out`. False: not this one's.
  bool read(PosixFiles& files, Args a, const nimbus::orch::Principal& who, const nimbus::orch::FileToolsConfig& cfg,
            nimbus::orch::ToolResult& out) {
    namespace o = nimbus::orch;
    const o::StorePath sp = o::storePathFor(a["path"] | "");
    const o::DocKind kind = o::docKindForName(sp.name);
    const bool pdf = o::namesPdf(sp.name);
    if (!sp.ok() || (kind == o::DocKind::None && !pdf)) return false;
    agent::plain::HelperFile f;
    f.name = sp.str();
    std::string bytes;
    if (!hostedFindFile(files, who, f) || !fsutil::readFile(f.path, bytes)) return false;   // the library says so
    std::lock_guard<std::mutex> g(mu_);
    const size_t at = std::hash<std::string>()(bytes);
    const Words* w = find(f.name, bytes.size(), at);
    if (!w && pdf && !holdsPdf(bytes)) w = keep(noPdf(f.name, bytes.size(), at));
    if (!w && pdf) {
      if (!run || !closed) return false;
      const PdfClosed no = closed();
      if (!no.why.empty()) return out = notNow(f.name, no), true;
    }
    if (!w) {
      Words fresh = pdf ? ofPdf(bytes) : ofOffice(kind, bytes);
      if (fresh.again && ++tries_[f.name] >= kTriesATurn) endTries(fresh);
      fresh.path = f.name, fresh.size = bytes.size(), fresh.hash = at;
      w = keep(std::move(fresh));
    }
    out = w->why.empty() ? page(*w, a, who, cfg) : failed(*w);
    return true;
  }

  // A turn begins: a file whose run failed may be tried again.
  void newTurn() {
    std::lock_guard<std::mutex> g(mu_);
    tries_.clear();
    for (Words& w : kept_) w.again |= w.spent, w.spent = false;
  }

 private:
  struct Words {
    std::string path;
    size_t size = 0, hash = 0;
    std::string text, why;
    const char* note = doc_read::tool_results::kTextOf;
    bool account = false, again = false;   // `why` states the owner's account; the next read may go better
    bool spent = false;                    // ... but not in this turn: its runs for this file failed
  };
  static constexpr size_t kKept = 64, kKeptBytes = 8u * 1024 * 1024;
  static constexpr uint32_t kPdfLimitS = 50;
  enum Exit : int { kNotEnded = -1, kDone = 0, kIsLocked = 3, kIsDamaged = 4, kIsCut = 5 };   // script()'s own; any other says nothing of the file

  // Lane E2-CURA. The head of a PDF stands at its start, or a few bytes behind it. Without one there is nothing to buy a run for.
  static bool holdsPdf(const std::string& bytes) { return std::string_view(bytes).substr(0, 1024).find("%PDF-") != std::string_view::npos; }
  static Words noPdf(const std::string& path, size_t size, size_t hash) {
    Words w;
    w.path = path, w.size = size, w.hash = hash;
    w.why = doc_read::tool_results::kDamaged;
    return w;
  }
  // A run is paid whatever came of it: a file whose runs fail is not bought at each read of one turn.
  static constexpr int kTriesATurn = 2;
  static void endTries(Words& w) {
    const std::string after = doc_read::tool_results::kPdfAgain;
    w.again = false, w.spent = true;
    if (w.why.size() > after.size() && !w.why.compare(w.why.size() - after.size(), after.size(), after)) w.why.resize(w.why.size() - after.size());
  }

  static nimbus::orch::ToolResult failed(const Words& w) {
    const std::string line = w.path + w.why;
    return w.account ? nimbus::orch::ToolResult::failAccount(line) : nimbus::orch::ToolResult::fail(line);
  }

  static nimbus::orch::ToolResult notNow(const std::string& path, const PdfClosed& no) {
    namespace tr = doc_read::tool_results;
    const std::string helper = no.helper ? tr::kPdfHelper : "", line = path + tr::kPdfClosed + no.why + helper;
    return no.account ? nimbus::orch::ToolResult::failAccount(line, path + tr::kPdfClosedOthers + helper) : nimbus::orch::ToolResult::fail(line);
  }

  // The one read last stands first, and the last ones go: a book of texts read in turn is not taken out twice.
  const Words* find(const std::string& path, size_t size, size_t hash) {
    for (auto w = kept_.begin(); w != kept_.end(); ++w) {
      if (w->path != path || w->size != size || w->hash != hash || w->again) continue;
      kept_.splice(kept_.begin(), kept_, w);
      return &kept_.front();
    }
    return nullptr;
  }
  const Words* keep(Words&& w) {
    kept_.remove_if([&w](const Words& k) { return k.path == w.path; });
    kept_.push_front(std::move(w));
    size_t n = 0, bytes = 0;
    for (auto k = kept_.begin(); k != kept_.end(); ++n) {
      bytes += k->text.size();
      k = n && (n >= kKept || bytes > kKeptBytes) ? kept_.erase(k) : std::next(k);
    }
    return &kept_.front();
  }

  static Words ofOffice(nimbus::orch::DocKind kind, const std::string& bytes) {
    namespace tr = doc_read::tool_results;
    using No = nimbus::orch::DocText::No;
    nimbus::orch::DocText t = nimbus::orch::docText(kind, bytes);
    Words w;
    w.text = std::move(t.text);
    if (t.cut) w.note = tr::kCut;
    if (t.no == No::NoWords) w.why = tr::kNoWords;
    if (t.no == No::Locked) w.why = tr::kLocked;
    if (t.no == No::Damaged) w.why = tr::kDamaged;
    if (t.no == No::TooLarge) w.why = tr::kTooLarge;
    if (t.no == No::Unsafe) w.why = tr::kUnsafe;
    return w;
  }

  // The text layer, page by page, flushed as it goes: a run stopped at its limit gives the pages it had. It ends with an exit
  // code of the enum above; out of memory is none of them. pypdf says DependencyError for a protection the sandbox cannot open.
  static const char* script() {
    return "import sys, pypdf\n"
           "try:\n"
           "    r = pypdf.PdfReader('in.pdf')\n"
           "    if r.is_encrypted and not r.decrypt(''):\n"
           "        sys.exit(3)\n"
           "    pages = len(r.pages)\n"
           "except MemoryError:\n"
           "    raise\n"
           "except Exception as e:\n"
           "    print(type(e).__name__, file=sys.stderr)\n"
           "    sys.exit(3 if type(e).__name__ == 'DependencyError' else 4)\n"
           "left = 4000000\n"
           "size = failed = 0\n"
           "with open('out.txt', 'wb') as f:\n"
           "    for n in range(pages):\n"
           "        t = note = b''\n"
           "        try:\n"
           "            t = (r.pages[n].extract_text() or '').strip().replace(chr(0), '').encode('utf-8', 'replace')\n"
           "        except MemoryError:\n"
           "            raise\n"
           "        except Exception:\n"
           "            note = b' (not readable)'\n"
           "            failed += 1\n"
           "        size += len(t)\n"
           "        f.write(b'--- page %d of %d%s ---\\n%s\\n' % (n + 1, pages, note, t[:left].decode('utf-8', 'ignore').encode()))\n"
           "        f.flush()\n"
           "        left -= len(t)\n"
           "        if left < 0:\n"
           "            sys.exit(5)\n"
           "if failed and not size:\n"
           "    sys.exit(4)\n"
           "print(size)\n";
  }
  Words ofPdf(const std::string& bytes) const {
    namespace tr = doc_read::tool_results;
    Words w;
    if (bytes.size() > CodeAsk::kFileBytesMax) return w.why = tr::kPdfLarge, w;
    CodeAsk ask;
    ask.code = script();
    ask.limitS = kPdfLimitS;
    ask.files.push_back({"in.pdf", bytes});
    CodeRan r = run(ask);
    w.account = !r.ok && r.account;
    if (!r.ok) return notNamed(w, r.why, "");
    const int end = r.ended ? r.exit : kNotEnded;
    if (end == kIsLocked || end == kIsDamaged) return w.why = end == kIsLocked ? tr::kPdfLocked : tr::kDamaged, w;
    if (r.files.empty())
      return notNamed(w, r.timedOut ? tr::kPdfLate : !r.ended ? tr::kPdfNoResult : tr::kPdfBroke + std::to_string(r.exit), tr::kPdfAgain);
    if (end == kDone && std::atol(r.out.c_str()) == 0) return w.why = tr::kPdfNoText, w;
    w.text = std::move(r.files[0].bytes);
    if (end != kDone) w.note = end == kIsCut ? tr::kCut : tr::kPdfCut;
    return w;
  }
  // Nothing is known of the file: the next read asks again.
  static Words& notNamed(Words& w, const std::string& why, const char* after) {
    w.why = doc_read::tool_results::kPdfNotRead + why + after;
    w.again = true;
    return w;
  }

  // The library's read_file over the words, with the document's own path in its answer.
  static nimbus::orch::ToolResult page(const Words& w, Args a, const nimbus::orch::Principal& who, const nimbus::orch::FileToolsConfig& cfg) {
    const std::string stand = std::string(DocView::kProject) + "/" + DocView::kName;
    JsonDocument d;
    for (ArduinoJson::JsonPairConst kv : a) d[kv.key()] = kv.value();
    d["path"] = stand;
    DocView view(w.text, who.ns);
    nimbus::orch::ToolResult r = nimbus::orch::FileTools(view, cfg).read(d.as<Args>(), nimbus::orch::Principal(who));
    std::string& line = r.success ? r.output : r.error;
    if (line.compare(0, stand.size(), stand) == 0) line.replace(0, stand.size(), w.path);
    if (r.success) r.output.insert(std::min(r.output.find('\n'), r.output.size()), w.note);
    return r;
  }

  std::mutex mu_;
  std::list<Words> kept_;
  std::map<std::string, int> tries_;   // the failed runs of this turn, by file
};

}  // namespace nimbusd

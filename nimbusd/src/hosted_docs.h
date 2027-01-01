#pragma once
#include <ArduinoJson.h>

#include <functional>
#include <list>
#include <mutex>
#include <string>
#include <utility>

#include "engine2_parity.h"   // hostedFindFile
#include "hosted_code.h"      // CodeAsk, CodeRan
#include "nimbus/orch/doc_text.h"
#include "nimbus/orch/file_search.h"   // namesPdf
#include "nimbus/orch/file_tools.h"
#include "nimbus/orch/path_rules.h"
#include "posix_files.h"
#include "posix_fs.h"

// hosted_docs - read_file on a Word, Excel, PowerPoint or PDF file (lane E2-HAB1). The words come out here
// (nimbus/orch/doc_text.h) or, for a PDF, in Cumulo's sandbox, once; then the library's own read_file pages through them
// (offset, limit, tail) as through any text file. Where no sandbox can be had, a PDF keeps the library's one line: a helper
// reads it. Engine thread only, as a run is.
namespace nimbusd {

namespace doc_read {
namespace tool_results {
// After the first line of a page, "documents/plan.docx size=5120 lines=80 ...": what those numbers count.
inline constexpr char kTextOf[] = " (the text of this file)";
inline constexpr char kCut[] = " (the text of this file; more than 4 MB of it is not shown)";
inline constexpr char kPdfCut[] = " (the text of this file; its last pages are not in it, reading it took too long)";
// Why there is no text.
inline constexpr char kLocked[] = ": locked with a password, or an older format (.doc, .xls, .ppt) under a new name; no text to read";
inline constexpr char kDamaged[] = ": damaged, or not the kind of file its name says; no text to read";
inline constexpr char kTooLarge[] = ": too large to unpack here";
inline constexpr char kUnsafe[] = ": not read, it carries definitions that a document of this kind never needs";
inline constexpr char kPdfLarge[] = ": a PDF over 2.9 MB can't be read here";
inline constexpr char kPdfLocked[] = ": locked with a password; no text to read";
inline constexpr char kPdfNoText[] =
    ": no text in this PDF, its pages are pictures (a scan); a sub-agent given the file (agent_start, files) can look at them";
inline constexpr char kPdfNotRead[] = ": not read: ";   // and why the run failed
}  // namespace tool_results
}  // namespace doc_read

// The words of one document as a file of their own, for the library's read_file.
class DocView : public nimbus::orch::FileToolsIo {
 public:
  static constexpr char kProject[] = "document", kName[] = "its-text.txt";
  explicit DocView(const std::string& text) : text_(text) {
    nimbus::orch::FileEntry e;
    e.project = kProject;
    e.name = kName;
    e.bytes = uint32_t(text.size());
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

class HostedDocs {
 public:
  using Args = ArduinoJson::JsonObjectConst;
  // One run in the sandbox; null, or sandbox() false: none can be had.
  std::function<CodeRan(const CodeAsk&)> run;
  std::function<bool()> sandbox;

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
    if (!w && pdf && !(run && sandbox && sandbox())) return false;
    if (!w) {
      Words fresh = pdf ? ofPdf(bytes) : ofOffice(kind, bytes);
      fresh.path = f.name, fresh.size = bytes.size(), fresh.hash = at;
      w = keep(std::move(fresh));
    }
    out = w->why.empty() ? page(*w, a, who, cfg) : failed(*w);
    return true;
  }

 private:
  struct Words {
    std::string path;
    size_t size = 0, hash = 0;
    std::string text, why;
    const char* note = doc_read::tool_results::kTextOf;
    bool account = false, again = false;   // `why` states the owner's account; the next read may go better
  };
  static constexpr size_t kKept = 8;
  static constexpr uint32_t kPdfLimitS = 50;

  static nimbus::orch::ToolResult failed(const Words& w) {
    const std::string line = w.path + w.why;
    return w.account ? nimbus::orch::ToolResult::failAccount(line) : nimbus::orch::ToolResult::fail(line);
  }

  const Words* find(const std::string& path, size_t size, size_t hash) {
    for (const Words& w : kept_)
      if (w.path == path && w.size == size && w.hash == hash && !w.again) return &w;
    return nullptr;
  }
  const Words* keep(Words&& w) {
    kept_.remove_if([&w](const Words& k) { return k.path == w.path; });
    kept_.push_front(std::move(w));
    if (kept_.size() > kKept) kept_.pop_back();
    return &kept_.front();
  }

  static Words ofOffice(nimbus::orch::DocKind kind, const std::string& bytes) {
    namespace tr = doc_read::tool_results;
    using No = nimbus::orch::DocText::No;
    nimbus::orch::DocText t = nimbus::orch::docText(kind, bytes);
    Words w;
    w.text = std::move(t.text);
    if (t.cut) w.note = tr::kCut;
    if (t.no == No::Locked) w.why = tr::kLocked;
    if (t.no == No::Damaged) w.why = tr::kDamaged;
    if (t.no == No::TooLarge) w.why = tr::kTooLarge;
    if (t.no == No::Unsafe) w.why = tr::kUnsafe;
    return w;
  }

  // The text layer, page by page, flushed as it goes: a run stopped at its limit gives the pages it had. Exit 3: locked; 4: no PDF.
  static const char* script() {
    return "import sys, pypdf\n"
           "try:\n"
           "    r = pypdf.PdfReader('in.pdf')\n"
           "    if r.is_encrypted and not r.decrypt(''):\n"
           "        sys.exit(3)\n"
           "    pages = len(r.pages)\n"
           "except Exception as e:\n"
           "    print(type(e).__name__, file=sys.stderr)\n"
           "    sys.exit(4)\n"
           "size = 0\n"
           "with open('out.txt', 'w', encoding='utf-8', errors='replace') as f:\n"
           "    for n in range(pages):\n"
           "        try:\n"
           "            t = (r.pages[n].extract_text() or '').strip().replace(chr(0), '')\n"
           "        except Exception:\n"
           "            t = ''\n"
           "        size += len(t)\n"
           "        f.write('--- page %d of %d ---\\n%s\\n' % (n + 1, pages, t))\n"
           "        f.flush()\n"
           "        if size > 4000000:\n"
           "            sys.exit(5)\n"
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
    if (!r.ok) {
      w.why = tr::kPdfNotRead + r.why;
      w.account = r.account;
      w.again = true;
      return w;
    }
    if (r.exit == 3) return w.why = tr::kPdfLocked, w;
    if (r.files.empty() || r.exit == 4) return w.why = tr::kDamaged, w;
    if (r.exit == 0 && !r.timedOut && std::atol(r.out.c_str()) == 0) return w.why = tr::kPdfNoText, w;
    w.text = std::move(r.files[0].bytes);
    if (r.timedOut) w.note = tr::kPdfCut;
    if (r.exit == 5) w.note = tr::kCut;
    return w;
  }

  // The library's read_file over the words, with the document's own path in its answer.
  static nimbus::orch::ToolResult page(const Words& w, Args a, const nimbus::orch::Principal& who, const nimbus::orch::FileToolsConfig& cfg) {
    const std::string stand = std::string(DocView::kProject) + "/" + DocView::kName;
    JsonDocument d;
    for (ArduinoJson::JsonPairConst kv : a) d[kv.key()] = kv.value();
    d["path"] = stand;
    DocView view(w.text);
    nimbus::orch::ToolResult r = nimbus::orch::FileTools(view, cfg).read(d.as<Args>(), nimbus::orch::Principal(who));
    std::string& line = r.success ? r.output : r.error;
    if (line.compare(0, stand.size(), stand) == 0) line.replace(0, stand.size(), w.path);
    if (r.success) r.output.insert(std::min(r.output.find('\n'), r.output.size()), w.note);
    return r;
  }

  std::mutex mu_;
  std::list<Words> kept_;
};

}  // namespace nimbusd

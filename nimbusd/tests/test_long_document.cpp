// test_long_document - lane E2-CURE: a person sends a long document and gets an answer that read it to its end.
//
// The whole daemon runs (day_one_rig.h); Telegram, Cumulo and the model are a server on this machine, nothing is paid. The
// model reads the next page as long as the last one names a next_offset, then says HEAVY. Each line: one head, one file, in
// a fresh chat and after twelve answers of 3,000 characters.
//   heads   gpt-5.6 and Claude over Cumulo; and a body of 85,000 B, what a custom endpoint has (an instance knows no custom
//           endpoint of a person; NIMBUSD_E2_BODY_CAP gives the same limit);
//   files   Word, PDF, plain text and a table of very short lines, 100 KB and 500 KB of words.
// Checked: the answer reaches the person; the request it came from holds the last words; no request is over the limit; no
// page is asked for twice and no request is sent twice.
#define main nimbusd_main
#include "../src/main.cpp"
#undef main

#include <set>

#include "day_one_rig.h"
#include "office_files.h"

namespace {

using namespace dayone;

const char kLastWords[] = "the last clause is the one about the lighthouse";

struct HeadRow {
  const char* name;
  const char* model;     // the owner's choice; "": what the instance starts with
  const char* bodyCap;   // NIMBUSD_E2_BODY_CAP; "": none
  size_t cap;
};
const HeadRow kHeads[] = {{"gpt-5.6 over Cumulo", "", "", 360000},
                          {"Claude over Cumulo", "anthropic/claude-sonnet-5-5", "", 292000},
                          {"a body of 85,000 B", "", "85000", 85000}};

std::string paragraph(int i) {
  return "Paragraph " + std::to_string(i) + " of the contract says what the parties agree on, who pays and until when.";
}

struct File {
  std::string name, bytes, pdfWords;
};
File fileOf(const std::string& kind, size_t size) {
  File f;
  f.name = "contract." + kind;
  std::string words;
  int i = 0;
  if (kind == "csv") {
    for (words = "a,b\n"; words.size() < size; ++i) words += std::to_string(i % 10) + "," + std::to_string(i * 7 % 10) + "\n";
    f.bytes = words + "9," + kLastWords + "\n";
  } else if (kind == "docx") {
    for (; words.size() < size; ++i) words += "<w:p><w:r><w:t>" + paragraph(i) + "</w:t></w:r></w:p>", size += 31;   // the marks are no words
    f.bytes = ndtest::zipOf({{"word/document.xml", "<w:document><w:body>" + words + "<w:p><w:r><w:t>" + kLastWords + "</w:t></w:r></w:p></w:body></w:document>"}});
  } else if (kind == "pdf") {
    const int pages = int(size / 2500) + 1;
    for (int p = 1; p <= pages; ++p) {
      words += "--- page " + std::to_string(p) + " of " + std::to_string(pages) + " ---\n";
      for (const size_t end = words.size() + 2400; words.size() < end; ++i) words += paragraph(i) + "\n";
    }
    f.bytes = "%PDF-1.7 x";
    f.pdfWords = words + kLastWords + "\n";
  } else {
    for (; words.size() < size; ++i) words += paragraph(i) + "\n";
    f.bytes = words + kLastWords + "\n";
  }
  return f;
}

// The router's answers of day_one_rig.h, with both heads, the words of a long PDF, and a model that reads on.
struct Reader {
  World w;
  sp::ScriptedProvider model;   // by the path: Responses or Messages
  std::string pdfWords, path;
  std::vector<std::string> bodies;
  std::set<std::string> different;
  std::set<unsigned long long> offsets;
  size_t pages = 0, twice = 0;
  bool reading = false, sawTheEnd = false;
  size_t sent = 0;

  Reader() {
    w.server->setHandler([this](const ndtest::FakeRouter::Seen& s) { return answer(s); });
  }
  World::Answer answer(const ndtest::FakeRouter::Seen& s) {
    if (ends(s.path, "/router/models") && !has(s.path, "app.cumulo"))
      return {200, "{\"object\":\"list\",\"data\":[{\"id\":\"openai/gpt-5.6\",\"object\":\"model\",\"owned_by\":\"openai\"},"
                   "{\"id\":\"anthropic/claude-sonnet-5-5\",\"object\":\"model\",\"owned_by\":\"anthropic\"}]}"};
    if (ends(s.path, "/code/run") && !pdfWords.empty())
      return {200, "{\"exit\":0,\"timed_out\":false,\"stdout\":\"" + std::to_string(pdfWords.size()) + "\\n\",\"stderr\":\"\",\"cut\":false,\"files\":"
                   "[{\"name\":\"out.txt\",\"type\":\"text/plain\",\"base64\":\"" + base64(pdfWords) + "\"}],\"left_out\":[]}"};
    if (has(s.body, "\"name\":\"send\"") && !has(s.body, "\"type\":\"web_search") && !has(s.path, "api.telegram.org")) return ofModel(s);
    return w.answer(s);
  }
  World::Answer ofModel(const ndtest::FakeRouter::Seen& s) {
    std::lock_guard<std::mutex> lk(w.mu);
    sp::Step step = reading ? next(s.body, ends(s.path, "/messages") ? sp::Dialect::Anthropic : sp::Dialect::Responses)
                            : sp::say("Answer " + std::to_string(bodies.size()) + " " + std::string(2990, 'w'));
    const size_t kept = std::min(sent, s.body.size());   // what the request before brought comes from the cache
    step.usage.input = uint32_t((s.body.size() - kept) / 4);
    step.usage.cacheRead = uint32_t(kept / 4);
    sent = s.body.size();
    bodies.push_back(s.body);
    different.insert(s.body);
    step.model = ends(s.path, "/messages") ? "claude-sonnet-5-5" : "gpt-5.6";
    model.push(step);
    agent::HttpRequest q;
    q.method = "POST";
    q.path = s.path;
    q.body = s.body;
    agent::HttpResponse r;
    std::string err;
    if (!model.exec(q, r, err)) return {500, err};
    return {r.status, r.body};
  }
  sp::Step next(const std::string& body, sp::Dialect d) {
    sp::RequestView v;
    (void)sp::parseRequest(d, body, v);
    std::string newest;
    if (pages)
      for (const auto& m : v.messages)
        for (const auto& b : m.blocks)
          if (b.kind == sp::BlockKind::ToolResult) newest = b.text;
    unsigned long long from = 0;
    if (!pages) {
      for (const auto& m : v.messages)
        for (const auto& b : m.blocks)
          if (b.kind == sp::BlockKind::Text && !fileIn(b.text, "inbox").empty()) path = fileIn(b.text, "inbox");
      if (path.empty()) return sp::say("No file is named.");
    } else {
      if (!has(newest, " bytes ")) return sp::say("No page came: " + newest.substr(0, 300));
      const size_t at = newest.rfind("\nnext_offset=");
      if (at == std::string::npos) {
        sawTheEnd = has(newest, kLastWords);
        return sp::say("HEAVY.");
      }
      from = std::strtoull(newest.c_str() + at + 13, nullptr, 10);
    }
    ++pages;
    twice += !offsets.insert(from).second;
    return sp::call("read_file", "{\"path\":\"" + path + "\",\"offset\":" + std::to_string(from) + "}");
  }
};

void readsToTheEnd(ndtest::Ctx& c, const HeadRow& h, const std::string& kind, size_t size, int before) {
  Reader r;
  Daemon d(r.w, "longdoc");
  if (*h.bodyCap) setenv("NIMBUSD_E2_BODY_CAP", h.bodyCap, 1);
  else unsetenv("NIMBUSD_E2_BODY_CAP");
  d.start(kKey);
  d.pairs();
  if (*h.model) c.eqi(d.page("POST", "/api/orch", std::string("orchM_cumulo=") + h.model).first, 200, "the owner chooses the model");
  for (int i = 0; i < before; ++i) {
    r.w.writes("Tell me more, part " + std::to_string(i));
    const std::string want = "Answer " + std::to_string(i) + " ";
    c.ok(r.w.gets("text", want, 20000), want + "came");
  }
  const File f = fileOf(kind, size);
  size_t first = 0;
  r.w.set([&](World&) { r.pdfWords = f.pdfWords, r.reading = true, first = r.bodies.size(); });
  r.w.file("D1", f.bytes);
  r.w.comes("\"document\":{\"file_id\":\"D1\",\"file_name\":" + quoted(f.name) + ",\"file_size\":" + std::to_string(f.bytes.size()) + "},\"caption\":\"Read it\"");
  const bool came = r.w.gets("text", "HEAVY.", 60000);
  d.stop();
  size_t largest = 0, asked = r.bodies.size() - first;
  for (size_t i = first; i < r.bodies.size(); ++i) largest = std::max(largest, r.bodies[i].size());
  char what[300];
  std::snprintf(what, sizeof what, "%s, %s, %zu B of words, after %d answers: %zu pages, %zu requests, largest %zu B", h.name, f.name.c_str(), size, before,
                r.pages, asked, largest);
  std::printf("  %s\n", what);
  const std::string w = what;
  c.ok(came, w + ": answered" + (came ? "" : "\n" + r.w.all().substr(0, 1500)));
  c.ok(r.sawTheEnd, w + ": with the last words before it");
  c.ok(largest > 0 && largest <= h.cap, w + ": no request over the limit");
  c.eqi(long(r.twice), 0, w + ": no page asked for twice");
  c.eqi(long(r.different.size()), long(r.bodies.size()), w + ": no request sent twice");
  c.eqi(long(asked), long(r.pages + 1), w + ": one request a page and one for the answer");
}

}  // namespace

// Arguments (all or none): the head's place in kHeads, the file's kind, KB of words, answers before it.
int main(int argc, char** argv) {
  nimbus::orch::setPlace(nimbus::orch::Place::Instance);
  ndtest::Ctx c;
  c.suite = "a long document is read to its end";
  std::printf("=== %s ===\n", c.suite);
  if (argc == 5) {
    readsToTheEnd(c, kHeads[std::atoi(argv[1])], argv[2], size_t(std::atoi(argv[3])) * 1000, std::atoi(argv[4]));
  } else {
    for (const HeadRow& h : kHeads)
      for (const char* kind : {"docx", "pdf", "txt", "csv"})
        for (const size_t kb : {100, 500})
          for (const int before : {0, 12}) readsToTheEnd(c, h, kind, kb * 1000, before);
  }
  std::printf("\n%d checks, %d failures\n", c.checks, c.failures);
  std::printf("%s\n", c.failures ? "FAILED" : "PASSED");
  return c.failures ? 1 : 0;
}

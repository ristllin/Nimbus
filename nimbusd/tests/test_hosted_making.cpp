// test_hosted_making - lane E2-HAB1: what a Virtual Nimbus with only a Cumulo key makes and reads, over the daemon's own
// parts and offline (a scripted head, an injected transport; no key is real, nothing is paid):
//   (a) code in Cumulo's sandbox: closed until its price was told, once; the page's card and switch; over a restart;
//   (b) run_code in the web chat: the request, where the files it made go, the picture that shows with the answer, the count;
//   (c) every refusal by status and code, and no request where nothing may be paid or the files are wrong;
//   (d) a file that others wrote goes in: the result and what it stored are theirs; a member's own files only;
//   (e) a run that fails or is stopped: its errors are read, its files are kept;
//   (f) pdf_write, with no key at all: stored, never over another file unless the call says so, never another person's;
//   (g) read_file on a Word file, and on a PDF: one run while its text is kept, a scan, why it was not read, no sandbox;
//   (h) every ability times a Cumulo key that pays, one without credit and no key: the tool is there, or the one line of the
//       request that says why not;
//   (i) a PDF in a routine, a reminder and a wake-up: a run is bought only where the owner opened paid work to it.
#include <chrono>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include "ability_instance.h"
#include "hosted_loops.h"
#include "office_files.h"

namespace sp = harness_test::scripted;
namespace o = nimbus::orch;
namespace tr = nimbusd::code_tool::tool_results;
using harness_test::Exchange;
using ndtest::answer;
using ndtest::count;
using ndtest::has;
using o::Ability;
using o::AbilityState;

namespace {

const char kCode[] = "{\"id\":\"code\",\"open\":true,\"via\":[{\"upstream\":\"cumulo\",\"path\":\"/v1/code/run\",\"model\":\"gpt-6-luna\",\"unit\":\"run\","
                     "\"micro_usd\":30000,\"credits\":5,\"credits_max\":5}]}";
const char kOthersRows[] =
    "{\"id\":\"web_search\",\"open\":true,\"via\":[{\"upstream\":\"openai\",\"path\":\"/v1/responses\",\"model\":\"gpt-6-luna\",\"micro_usd\":12000,\"credits\":2,"
    "\"credits_max\":5,\"cap\":2}]},"
    "{\"id\":\"image\",\"open\":true,\"via\":[{\"upstream\":\"openai\",\"path\":\"/v1/images/generations\",\"model\":\"gpt-image-2.5-flare\",\"quality\":"
    "\"medium\",\"micro_usd\":13200,\"credits\":2,\"credits_max\":8}]},"
    "{\"id\":\"voice_in\",\"open\":true,\"via\":[{\"upstream\":\"openai\",\"path\":\"/v1/audio/transcriptions\",\"model\":\"gpt-4o-mini-transcribe\",\"micro_usd\":3000,"
    "\"credits\":1,\"credits_max\":1}]},"
    "{\"id\":\"voice_out\",\"open\":true,\"via\":[{\"upstream\":\"openai\",\"path\":\"/v1/audio/speech\",\"model\":\"gpt-4o-mini-tts\",\"voice\":\"alloy\",\"micro_usd\":15000,"
    "\"credits\":1,\"credits_max\":4}]}";
const char kRun[] = "/router/cumulo/v1/code/run";
const char kPng[] = "\x89PNG\r\n\x1A\n";
const std::string kChart = std::string(kPng, 8) + std::string(200, 'c');

std::string listOf(const std::string& rows) { return "{\"v\":1,\"charged\":true,\"abilities\":[" + rows + "]}"; }
// The same rows closed, for an account without credit or for a reason of Cumulo's own.
std::string closed(std::string rows, const std::string& reason = "insufficient_credits") {
  for (size_t at = rows.find("\"open\":true"); at != std::string::npos; at = rows.find("\"open\":true", at))
    rows.replace(at, 11, "\"open\":false,\"reason\":\"" + reason + "\"");
  return rows;
}
std::string base64(const std::string& raw) {
  std::string out;
  for (size_t i = 0; i < agent::base64Len(raw.size()); ++i)
    out += agent::detail::b64At(reinterpret_cast<const uint8_t*>(raw.data()), raw.size(), i);
  return out;
}
struct Out {
  std::string name, bytes;
};
Exchange ran(const std::vector<Out>& files, const std::string& printed = "", int exit = 0, const std::string& errors = "", bool late = false,
             const std::string& left = "") {
  JsonDocument d;
  if (late) d["exit"] = nullptr;
  else d["exit"] = exit;
  d["timed_out"] = late;
  d["stdout"] = printed;
  d["stderr"] = errors;
  d["cut"] = false;
  d["files"].to<JsonArray>();
  for (const Out& f : files) {
    JsonObject e = d["files"].add<JsonObject>();
    e["name"] = f.name;
    e["type"] = "application/octet-stream";
    e["base64"] = base64(f.bytes);
  }
  d["left_out"].to<JsonArray>();
  if (!left.empty()) {
    JsonObject o = d["left_out"].add<JsonObject>();
    o["name"] = left;
    o["bytes"] = 12000000;
  }
  std::string body;
  serializeJson(d, body);
  return answer(nimbusd::kCumuloHost, kRun, 200, body);
}
// Cumulo's answer when the sandbox ended and left nothing (apps/api router-code.ts).
Exchange noResult() {
  return answer(nimbusd::kCumuloHost, kRun, 200,
                "{\"exit\":null,\"timed_out\":false,\"stdout\":\"\",\"stderr\":\"The sandbox ended without a result: it ran out of memory, of disk "
                "or of time.\",\"cut\":false,\"files\":[],\"left_out\":[]}");
}
Exchange pages(const std::string& words) { return ran({{"out.txt", "--- page 1 of 1 ---\n" + words + "\n"}}, "9\n"); }

// What the limits hear of a run: it is no picture and no speech, so ability_instance.h's own meter does not count it.
struct Heard {
  int n = 0;
  uint64_t micro = 0;
  std::string who;
};
Heard& heard() {
  static Heard h;
  return h;
}

struct Inst : ndtest::AbilityInst {
  explicit Inst(const std::string& tag, const char* env = "CUMULO_API_KEY") : AbilityInst(tag, env) {
    heard() = Heard();
    o::installSeamMeter(+[](o::SpendSeam seam, const char* provider, const o::TurnSpend&, uint64_t micro) {
      if (seam != o::SpendSeam::Sub) return;
      ++heard().n;
      heard().micro = micro;
      heard().who = provider;
    });
  }
  void ready() {
    list(200, listOf(kCode));
    told();
  }
  static o::Principal owner() {
    o::Principal p;
    p.ns = o::kOwnerNs;
    p.role = o::Role::Admin;
    p.owner = true;
    return p;
  }
  o::ToolResult tool(const char* name, const std::string& args, const o::Principal& who = owner()) {
    JsonDocument d;
    (void)deserializeJson(d, args);
    return host->registry().dispatch(name, d.as<JsonObjectConst>(), who);
  }
  // One turn: the head runs code and then says `reply`. What the head read of it.
  std::string turn(const std::string& args, const std::string& chat = "owner", const std::string& tool = "run_code") {
    model.push(sp::call("more", "{\"name\":\"" + tool + "\",\"args\":" + args + "}"));
    model.push(sp::say("Here it is."));
    (void)host->say(chat, "Make it.", chat == "owner" ? "web" : "tg");
    return model.last().body;
  }
  size_t runs() const { return sentTo(kRun); }
  std::vector<std::string> in(const std::string& project) const {
    std::vector<std::string> out;
    for (const auto* e : rig->files().store().list(project)) out.push_back(o::plainCopy(e->name) + (e->outside ? " (others)" : ""));
    return out;
  }
  void put(const std::string& p, const std::string& n, const std::string& bytes, const std::string& ns = o::kOwnerNs) {
    std::string err;
    if (!rig->files().put(p, n, bytes, err, ns)) std::printf("  not stored: %s\n", err.c_str());
  }
};
using Names = std::vector<std::string>;

// A switch of the page. 503: the instance was busy for a moment and nothing changed, so the page's person tries again.
long turned(Inst& i, const std::string& form) {
  long status = 503;
  for (int n = 0; n < 100 && status == 503; ++n) {
    if (n) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    status = i.call("POST", "/api/orch", form).status;
  }
  return status;
}

void caseTold(ndtest::Ctx& c) {
  std::printf("  (a) code runs: the price first, the page's card, the switch\n");
  Inst i("hm-a");
  c.eq(i.started, "", "the host starts");
  c.ok(i.rig->codeState() == AbilityState::NotRead && !i.rig->codeView().known, "no list yet");
  i.list(200, listOf(kCode));
  c.ok(i.rig->codeState() == AbilityState::NotTold, "with the list, still closed: its price was not told");
  c.ok(has(i.tool("run_code", "{\"code\":\"1\"}").error, "not open yet") && i.runs() == 0, "a call by name reads so, and nothing is asked");
  i.told();
  std::string ring = i.ring();
  c.ok(i.rig->codeState() == AbilityState::Ok && count(ring, "run code in a sandbox") == 1, "told once, then open: " + ring);
  c.ok(has(ring, "go to OpenAI"), "and where the code and its files go");
  c.ok(has(ring, "about 5 credits") && has(ring, "open Abilities on") && has(ring, "your Cumulo key"), "with the price, the payer and where to turn it off");
  i.told();
  c.eqi((long)count(i.ring(), "run code in a sandbox"), 1, "and not again");
  i.again();
  c.ok(i.rig->codeState() == AbilityState::Ok, "after a restart it is open at once");
  std::string page = i.call("GET", "/api/abilities").body;
  c.ok(has(page, "\"id\":\"code\"") && has(page, "\"state\":\"ok\"") && has(page, "About 5 credits a run") && has(page, "\"id\":\"search\""), "the page's card beside the others: " + page);
  i.eng->start();
  c.eqi(turned(i, "codeOn=0"), 200, "the switch on the page");
  c.ok(i.rig->codeState() == AbilityState::Off && has(i.tool("run_code", "{\"code\":\"1\"}").error, "code runs are off"), "off: a call by name says who can turn it on");
  c.eqi(turned(i, "codeOn=1"), 200, "and back");
  c.ok(i.rig->codeState() == AbilityState::Ok, "open again");
  i.eng->stop();
  std::string dear = listOf(kCode);
  dear.replace(dear.find("\"credits\":5"), 11, "\"credits\":7");
  i.list(200, dear);
  c.ok(i.rig->codeState() == AbilityState::NotTold, "a higher price is told before it is paid");

  Inst own("hm-a2", "ANTHROPIC_API_KEY");
  c.ok(own.rig->codeState() == AbilityState::NoKey && has(own.tool("run_code", "{\"code\":\"1\"}").error, "no Cumulo key"), "without a Cumulo key: the one thing that is missing");
  page = own.call("GET", "/api/abilities").body;
  c.ok(has(page, "This needs a Cumulo key"), "and the page's card says it too");
}

// The request of caseWeb's first run.
void asksCumulo(ndtest::Ctx& c, Inst& i) {
  const agent::HttpRequest& q = i.lastTo(kRun);
  JsonDocument d;
  (void)deserializeJson(d, q.body);
  c.ok(q.host == nimbusd::kCumuloHost && q.method == "POST" && ndtest::headerOf(q, "Authorization") == "Bearer cumulo_sk_test_ability", "to Cumulo, with its key");
  c.ok(d["language"] == "python" && d["code"] == "print('done')" && d["time_limit_s"] == 30, "the code and its limit: " + q.body);
  c.ok(d["files"].size() == 2 && d["files"][0]["name"] == "sales.csv" && d["files"][1]["name"] == "old-sales.csv" &&
           d["files"][0]["base64"] == base64("month,sum\nMay,7\n"),
       "both files, the second under a name of its own");
  c.ok(q.timeoutMs == 65000 && ndtest::deadlineOf(q) == "60000", "and when it ends at the latest: " + std::to_string(q.timeoutMs));
}
void caseWeb(ndtest::Ctx& c) {
  std::printf("  (b) run_code in the web chat\n");
  Inst i("hm-b");
  i.ready();
  i.put("notes", "sales.csv", "month,sum\nMay,7\n");
  i.put("old", "sales.csv", "month,sum\nMay,5\n");
  i.http.script.push_back(ran({{"chart.png", kChart}, {"Sales report.docx", "docx bytes"}}, "done\n", 0, "", false, "big.bin"));
  const std::string r = i.turn("{\"code\":\"print('done')\",\"files\":[\"notes/sales.csv\",\"old/sales.csv\"]}");
  c.eqi((long)i.runs(), 1, "one request");
  asksCumulo(c, i);
  c.ok(has(r, "old/sales.csv is in its folder as old-sales.csv"), "which the head reads");
  c.ok(i.in("images") == Names{"chart.png"} && i.in("documents").size() == 1 && has(i.in("documents")[0], ".docx"), "the picture in images, the document in documents");
  c.ok(has(r, "printed:\\ndone") && has(r, "saved images/chart.png (208 bytes)") && has(r, "saved documents/") && has(r, "left out, past 10 files or 10 MB: big.bin (12000000 bytes)"),
       "what it printed and where each file is: " + r.substr(r.size() > 900 ? r.size() - 900 : 0));
  c.ok(has(r, "The pictures show in this chat with the answer.") && has(r, "Files list"), "and how the person gets them");
  c.ok(has(i.ring(), "\"file\":\"images/chart.png\""), "the answer shows the picture");
  c.ok(heard().n == 1 && heard().who == "cumulo" && heard().micro == 50000, "and the limits hear of five credits: " + std::to_string(heard().micro));
  i.http.script.push_back(ran({{"chart.png", kChart}}));
  (void)i.turn("{\"code\":\"x\"}");
  c.ok(i.in("images").size() == 2, "a second chart does not replace the first");
}

void caseRefusals(ndtest::Ctx& c) {
  std::printf("  (c) refusals\n");
  Inst i("hm-c");
  i.ready();
  i.put("notes", "big.bin", std::string(3000000, 'x'));
  const std::pair<const char*, const char*> wrong[] = {
      {"{\"code\":\"\"}", "code is empty"},
      {"{\"code\":\"1\",\"time_limit_s\":61}", "1 to 60"},
      {"{\"code\":\"1\",\"time_limit_s\":0}", "1 to 60"},
      {"{\"code\":\"1\",\"files\":[\"a/1\",\"a/2\",\"a/3\",\"a/4\",\"a/5\",\"a/6\",\"a/7\",\"a/8\",\"a/9\",\"a/10\",\"a/11\"]}", "at most 10 paths"},
      {"{\"code\":\"1\",\"files\":[\"notes/none.txt\"]}", "no file notes/none.txt"},
      {"{\"code\":\"1\",\"files\":[\"../../etc/passwd\"]}", "no file ../../etc/passwd"},
      {"{\"code\":\"1\",\"files\":[\"notes/big.bin\"]}", "larger than 2.9 MB"},
  };
  for (const auto& w : wrong) {
    const o::ToolResult r = i.tool("run_code", w.first);
    c.ok(!r.success && has(r.error, "not run: ") && has(r.error, w.second), std::string(w.second) + ": " + r.error);
  }
  c.eqi((long)i.runs(), 0, "nothing was asked for any of them");
  const auto refusal = [&i](int status, const std::string& code) {
    i.http.script.push_back(answer(nimbusd::kCumuloHost, kRun, status, "{\"error\":\"" + code + "\",\"reason\":\"" + code + "\",\"charged\":false,\"retryable\":false}"));
    return i.tool("run_code", "{\"code\":\"1\"}").error;
  };
  std::string r = refusal(429, "rate_limited");
  c.ok(has(r, "too many runs") && i.rig->codeState() == AbilityState::Ok, "too many runs: this call alone: " + r);
  r = refusal(400, "invalid_request");
  c.ok(has(r, "Cumulo refused it and charged nothing (invalid_request)") && i.rig->codeState() == AbilityState::Ok, "a refused request: " + r);
  r = refusal(403, "native_tool_not_metered");
  c.ok(i.rig->codeState() == AbilityState::NotOffered && has(i.tool("run_code", "{\"code\":\"1\"}").error, "doesn't offer code runs"), "a key without runs: closed until the next list: " + r);
  i.list(200, listOf(kCode));
  c.ok(i.rig->codeState() == AbilityState::Ok, "which opens it again");
  const int before = heard().n;
  i.http.script.push_back(answer(nimbusd::kCumuloHost, kRun, 504, ndtest::timedOut()));
  r = i.tool("run_code", "{\"code\":\"1\"}").error;
  c.ok(has(r, "nothing was charged") && heard().n == before, "the sandbox did not start: " + r);
  i.http.script.push_back(answer(nimbusd::kCumuloHost, kRun, 200, "<html>"));
  r = i.tool("run_code", "{\"code\":\"1\"}").error;
  c.ok(has(r, "could not be read") && heard().n == before + 1, "an answer that is none was paid for: " + r);
  r = refusal(402, "insufficient_credits");
  c.ok(i.rig->codeState() == AbilityState::Paused, "no credit: paused, like everything over Cumulo: " + r);
}

void caseOthers(ndtest::Ctx& c) {
  std::printf("  (d) a file that others wrote, and a member\n");
  Inst i("hm-d");
  i.ready();
  i.put("inbox", "sent.csv", "a,b\n1,2\n");
  i.put("notes", "mine.csv", "a,b\n1,2\n");
  const o::Principal me = Inst::owner();
  auto& reg = i.host->registry();
  c.ok(nimbusd::hostedReadsOutside(i.rig->files(), reg, "more", "{\"name\":\"run_code\",\"args\":{\"code\":\"1\",\"files\":[\"notes/mine.csv\",\"inbox/sent.csv\"]}}", me) &&
           !nimbusd::hostedReadsOutside(i.rig->files(), reg, "more", "{\"name\":\"run_code\",\"args\":{\"code\":\"1\",\"files\":[\"notes/mine.csv\"]}}", me) &&
           !nimbusd::hostedReadsOutside(i.rig->files(), reg, "run_code", "{\"code\":\"1\"}", me),
       "a file from the inbox makes the call read outside text, one's own does not");
  i.http.script.push_back(ran({{"out.txt", "1,2"}}));
  c.ok(i.tool("run_code", "{\"code\":\"1\",\"files\":[\"inbox/sent.csv\"]}").success, "it runs");
  i.http.script.push_back(ran({{"own.txt", "1,2"}}));
  c.ok(i.tool("run_code", "{\"code\":\"1\",\"files\":[\"notes/mine.csv\"]}").success, "and with one's own file");
  c.ok((i.in("documents") == Names{"out.txt (others)", "own.txt"} || i.in("documents") == Names{"own.txt", "out.txt (others)"}), "what came of others' words keeps that mark");

  o::Principal ana;
  ana.ns = "4001";
  ana.role = o::Role::User;
  const size_t asked = i.runs();
  const o::ToolResult no = i.tool("run_code", "{\"code\":\"1\",\"files\":[\"notes/mine.csv\"]}", ana);
  c.ok(!no.success && has(no.error, "no file notes/mine.csv") && i.runs() == asked, "a member cannot hand in the owner's file: " + no.error);
  i.put("notes", "ana.csv", "x", "4001");
  i.http.script.push_back(ran({{"own.txt", "x"}}));
  const o::ToolResult hers = i.tool("run_code", "{\"code\":\"1\",\"files\":[\"notes/ana.csv\"]}", ana);
  c.ok(hers.success && has(hers.output, "saved documents/own-") && !has(hers.output, "own-2.txt"), "hers is stored under a name that tells nothing of the owner's: " + hers.output);
}

void filesFull(ndtest::Ctx& c, Inst& i) {
  for (int k = 0; k < 23; ++k) i.put("inbox", std::to_string(k) + "-doc.docx", std::string(2 * 1024 * 1024, 'x'));
  const size_t asked = i.runs();
  const int paid = heard().n;
  const o::ToolResult r = i.tool("run_code", "{\"code\":\"x\"}");
  c.ok(!r.success && has(r.error, "not run: ") && has(r.error, "48 MB") && i.runs() == asked && heard().n == paid, "Files is full: said before a run is paid: " + r.error);
}
void caseFails(ndtest::Ctx& c) {
  std::printf("  (e) code that fails or takes too long\n");
  Inst i("hm-e");
  i.ready();
  i.http.script.push_back(ran({}, "", 1, "NameError: name 'x' is not defined\n"));
  o::ToolResult r = i.tool("run_code", "{\"code\":\"x\"}");
  c.ok(!r.success && has(r.error, "ended with exit code 1") && has(r.error, "NameError"), "its errors: " + r.error);
  i.http.script.push_back(ran({{"half.csv", "1"}}, "", 0, "", true));
  r = i.tool("run_code", "{\"code\":\"x\",\"time_limit_s\":60}");
  c.ok(r.success && has(r.output, "stopped at its time limit of 60 s") && has(r.output, "saved documents/half.csv"), "stopped: what it had written is kept: " + r.output);
  c.ok(i.lastTo(kRun).timeoutMs == 95000, "a minute of code is waited for 95 seconds");
  i.http.script.push_back(ran({}));
  r = i.tool("run_code", "{\"code\":\"x\"}");
  c.ok(r.success && has(r.output, "printed nothing") && !has(r.output, "Files list"), "nothing printed, nothing made: " + r.output);
  i.http.script.push_back(noResult());
  r = i.tool("run_code", "{\"code\":\"x\"}");
  c.ok(!r.success && has(r.error, "ended without a result") && has(r.error, "out of memory") && !has(r.error, "ran to its end"), "a sandbox that left nothing: " + r.error);
  i.http.script.push_back(ran({{"\xD7\xA9\xD7\x9C.docx", "x"}, {"a\nb.txt", "y"}}));
  r = i.tool("run_code", "{\"code\":\"x\"}");
  c.ok(i.in("documents").size() == 3 && has(r.output, "saved documents/file.docx (1 bytes), named \xD7\xA9\xD7\x9C.docx by the code") &&
           has(r.output, "saved documents/a-b.txt (1 bytes), named a b.txt by the code"),
       "a name that Files cannot keep is told beside the one it got: " + r.output);
  filesFull(c, i);
}

// What the writer can print, and what it takes off.
void pdfLettersAndMarks(ndtest::Ctx& c, Inst& i) {
  o::ToolResult r = i.tool("pdf_write", "{\"path\":\"documents/cyr.pdf\",\"text\":\"Hello Ж\"}");
  c.ok(r.success && has(r.output, "not in its font, printed as ? (1)"), "what its font cannot print: " + r.output);
  r = i.tool("pdf_write", "{\"path\":\"documents/heb.pdf\",\"title\":\"PDF\",\"text\":\"\xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D \xD7\xA2\xD7\x95\xD7\x9C\xD7\x9D 2027\"}");
  c.ok(!r.success && has(r.error, "not written") && !has(r.error, "run_code") && !i.rig->files().has("documents/heb.pdf"), "a text it cannot print is refused: " + r.error);
  c.ok(!i.tool("pdf_write", "{\"path\":\"documents/\",\"text\":\"x\"}").success, "a folder is no name");
  r = i.tool("pdf_write", "{\"path\":\"notes/\xD7\xA9\xD7\x9C.pdf\",\"text\":\"x\"}");
  c.ok(has(r.output, "notes/document.pdf"), "nor is a row of hyphens: " + r.output);
  r = i.tool("pdf_write", "{\"path\":\"notes/marks\",\"text\":\"#### Small\\n**Bold** and `code`, 2 * 3 * 4, a*b [site](https://x.y/z)\\n---\\n> said\\n| **A** | *b* |\\n```\\nx = **y**\\n  # not a heading\\n```\"}");
  std::string bytes;
  c.ok(i.rig->files().fetch("notes", "marks.pdf", bytes) && has(bytes, "(Small) Tj") && has(bytes, "(Bold and code, 2 * 3 * 4, a*b site \\(https://x.y/z\\)) Tj") &&
           has(bytes, "(said) Tj") && has(bytes, "(A) Tj") && has(bytes, "(b) Tj") && has(bytes, "(x = **y**) Tj") && has(bytes, "(\xA0\xA0# not a heading) Tj") && !has(bytes, "(---)") && !has(bytes, "```"),
       "marks of Markdown that the writer does not know are not printed");
}
// Whose files it may write over, and where it may not write.
void pdfWhose(ndtest::Ctx& c, Inst& i) {
  o::Principal ana;
  ana.ns = "4001";
  ana.role = o::Role::User;
  o::ToolResult r = i.tool("pdf_write", "{\"path\":\"documents/cyr.pdf\",\"text\":\"mine now\"}", ana);
  c.ok(!r.success && has(r.error, "belongs to someone else"), "a member never writes over the owner's: " + r.error);
  r = i.tool("pdf_write", "{\"path\":\"documents/cyr.pdf\",\"text\":\"mine now\",\"if_exists\":\"replace\"}", ana);
  c.ok(!r.success && has(r.error, "belongs to someone else"), "nor when the call says replace: " + r.error);
  r = i.tool("pdf_write", "{\"path\":\"inbox/x.pdf\",\"text\":\"x\"}");
  c.ok(!r.success && has(r.error, "read-only"), "nor anybody into the inbox: " + r.error);
  c.ok(!i.tool("pdf_write", "{\"path\":\"x\",\"text\":\"x\"}").success && i.http.seen.empty(), "a path of one part is refused, and nothing was asked of anybody");
}
void casePdf(ndtest::Ctx& c) {
  std::printf("  (f) pdf_write, without any key for it\n");
  Inst i("hm-f", "ANTHROPIC_API_KEY");
  o::ToolResult r = i.tool("pdf_write", "{\"path\":\"documents/Offer 1\",\"title\":\"Offer\",\"text\":\"# Hello\\n- one\"}");
  std::string bytes;
  c.ok(r.success && has(r.output, "[file saved: documents/") && has(r.output, ".pdf] (1 page)") && has(r.output, "Files list"), "stored, and where: " + r.output);
  const Names docs = i.in("documents");
  c.ok(docs.size() == 1 && i.rig->files().fetch("documents", docs[0], bytes) && bytes.compare(0, 5, "%PDF-") == 0, "it is a PDF");
  i.put("documents", "contract.pdf", "%PDF-1.7 THE SIGNED ORIGINAL");
  r = i.tool("pdf_write", "{\"path\":\"documents/contract.pdf\",\"text\":\"A summary\"}");
  c.ok(r.success && has(r.output, "[file saved: documents/contract-2.pdf]") && has(r.output, "documents/contract.pdf was there already and stays"),
       "a name that is taken gets a number: " + r.output);
  c.ok(i.rig->files().fetch("documents", "contract.pdf", bytes) && has(bytes, "SIGNED ORIGINAL"), "the person's own file is as it was");
  r = i.tool("pdf_write", "{\"path\":\"documents/contract-2.pdf\",\"text\":\"A better summary\",\"if_exists\":\"replace\"}");
  c.ok(r.success && has(r.output, "[file saved: documents/contract-2.pdf]") && has(r.output, "replaced the one of that name") && i.in("documents").size() == 3,
       "replaced when the call says so: " + r.output);
  c.ok(!i.tool("pdf_write", "{\"path\":\"documents/contract-2.pdf\",\"text\":\"x\",\"if_exists\":\"yes\"}").success, "and by that word alone");
  pdfLettersAndMarks(c, i);
  pdfWhose(c, i);
  const std::string told = i.turn("{\"path\":\"documents/t.pdf\",\"text\":\"x\"}", "owner", "pdf_write");
  c.ok(has(told, "documents/t.pdf"), "and the assistant reaches it through more");
  Inst open("hm-f2");
  open.ready();
  r = open.tool("pdf_write", "{\"path\":\"documents/heb.pdf\",\"text\":\"\xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D\"}");
  c.ok(!r.success && has(r.error, "run_code"), "where code can be run, what can print it is named: " + r.error);
}

void readsWords(ndtest::Ctx& c, Inst& i) {
  o::ToolResult r = i.tool("read_file", "{\"path\":\"inbox/plan.docx\"}");
  c.ok(r.success && has(r.output, "inbox/plan.docx size=") && has(r.output, "(the text of this file)") && has(r.output, "The first line") && has(r.output, "The second line"),
       "the words of a Word file: " + r.output);
  r = i.tool("read_file", "{\"path\":\"inbox/plan.docx\",\"tail\":1}");
  c.ok(r.success && !has(r.output, "The first line") && has(r.output, "The second line"), "its last line: " + r.output);
  r = i.tool("read_file", "{\"path\":\"inbox/plan.docx\",\"offset\":99999}");
  c.ok(!r.success && has(r.error, "past the end"), "past its end: " + r.error);
  r = i.tool("read_file", "{\"path\":\"inbox/broken.xlsx\"}");
  c.ok(!r.success && has(r.error, "inbox/broken.xlsx: damaged"), "no zip: " + r.error);
  r = i.tool("read_file", "{\"path\":\"inbox/offer.pdf\"}");
  c.ok(!r.success && has(r.error, "inbox/offer.pdf: a PDF, not read here: not open yet") && i.runs() == 0, "a PDF while no list was read: " + r.error);
  i.put("inbox", "pics.docx", ndtest::wordFile(""));
  r = i.tool("read_file", "{\"path\":\"inbox/pics.docx\"}");
  c.ok(!r.success && has(r.error, "inbox/pics.docx: no text in it"), "a Word file without words: " + r.error);
}
// A PDF's words come out of a run in the sandbox, once for each file.
void readsPdf(ndtest::Ctx& c, Inst& i) {
  i.ready();
  i.http.script.push_back(ran({{"out.txt", "--- page 1 of 1 ---\nAn offer for a shed\n"}}, "19\n"));
  o::ToolResult r = i.tool("read_file", "{\"path\":\"inbox/offer.pdf\"}");
  c.ok(r.success && has(r.output, "inbox/offer.pdf size=") && has(r.output, "An offer for a shed"), "a PDF's words: " + r.output);
  c.ok(has(i.lastTo(kRun).body, base64("%PDF-1.7 offer")) && has(i.lastTo(kRun).body, "pypdf"), "taken out in the sandbox");
  r = i.tool("read_file", "{\"path\":\"inbox/offer.pdf\",\"limit\":2048}");
  c.ok(r.success && i.runs() == 1 && heard().n == 1, "read again: no second run");
  i.put("inbox", "offer.pdf", "%PDF-1.7 other");
  i.http.script.push_back(ran({{"out.txt", "--- page 1 of 1 ---\nAnother offer\n"}}, "13\n"));
  c.ok(has(i.tool("read_file", "{\"path\":\"inbox/offer.pdf\"}").output, "Another offer") && i.runs() == 2, "another file of that name is read anew");
  i.http.script.push_back(ran({{"out.txt", "--- page 1 of 2 ---\n\n--- page 2 of 2 ---\n\n"}}, "0\n"));
  r = i.tool("read_file", "{\"path\":\"inbox/scan.pdf\"}");
  c.ok(!r.success && has(r.error, "a scan") && has(r.error, "agent_start"), "a scan: what it is, and who can look at it: " + r.error);
  i.put("inbox", "locked.pdf", "%PDF-1.7 locked");
  i.http.script.push_back(ran({}, "", 3));
  c.ok(has(i.tool("read_file", "{\"path\":\"inbox/locked.pdf\"}").error, "locked with a password"), "a locked one");
  i.put("inbox", "late.pdf", "%PDF-1.7 late");
  i.http.script.push_back(answer(nimbusd::kCumuloHost, kRun, 429, "{\"error\":\"rate_limited\",\"reason\":\"rate_limited\",\"charged\":false,\"retryable\":true}"));
  c.ok(has(i.tool("read_file", "{\"path\":\"inbox/late.pdf\"}").error, "inbox/late.pdf: not read: too many runs"), "a run that was refused is not the file's fault");
  i.http.script.push_back(ran({{"out.txt", "--- page 1 of 1 ---\nLate\n"}}, "4\n"));
  c.ok(i.tool("read_file", "{\"path\":\"inbox/late.pdf\"}").success, "and the next read asks again");
}
// What a run that gave no words says, and whether the next read tries again.
void readsNoPdf(ndtest::Ctx& c, Inst& i) {
  const auto failed = [&](const char* name, Exchange e) {
    i.put("docs", name, std::string("%PDF-1.7 ") + name);
    i.http.script.push_back(std::move(e));
    return i.tool("read_file", std::string("{\"path\":\"docs/") + name + "\"}").error;
  };
  std::string why = failed("big.pdf", noResult());
  c.ok(has(why, "docs/big.pdf: not read: the sandbox ended without a result") && has(why, "may be whole") && has(why, "another run, at its price") && !has(why, "damaged"),
       "a sandbox that left nothing says nothing of the file: " + why);
  i.http.script.push_back(pages("Big"));
  c.ok(has(i.tool("read_file", "{\"path\":\"docs/big.pdf\"}").output, "Big"), "and the next read tries again");
  why = failed("slow.pdf", ran({}, "", 0, "", true));
  c.ok(has(why, "docs/slow.pdf: not read: no page of it was done after 50 s") && !has(why, "damaged"), "nor does a run that was stopped before the first page: " + why);
  i.http.script.push_back(pages("Slow"));
  c.ok(has(i.tool("read_file", "{\"path\":\"docs/slow.pdf\"}").output, "Slow"), "here too");
  why = failed("odd.pdf", ran({}, "", 1, "ModuleNotFoundError: No module named 'pypdf'\n"));
  c.ok(has(why, "docs/odd.pdf: not read: ") && has(why, "exit code 1") && !has(why, "damaged"), "nor does a program that broke: " + why);
  why = failed("torn.pdf", ran({}, "", 4));
  c.ok(has(why, "docs/torn.pdf: damaged"), "damaged is the program's own word for it: " + why);
  const size_t torn = i.runs();
  c.ok(has(i.tool("read_file", "{\"path\":\"docs/torn.pdf\"}").error, "damaged") && i.runs() == torn, "and is not asked again");
  // Lane E2-CURA: what is no PDF at all buys no run, whatever it is called.
  const size_t bought = i.runs();
  for (const std::string& bytes : {std::string(), std::string("a letter"), std::string(2000, ' ') + "%PDF-1.7 late"}) {
    i.put("docs", "named.pdf", bytes);
    why = i.tool("read_file", "{\"path\":\"docs/named.pdf\"}").error;
    c.ok(has(why, "docs/named.pdf: damaged, or not the kind of file its name says") && i.runs() == bought, std::to_string(bytes.size()) + " bytes that are no PDF: " + why);
  }
  i.put("docs", "lead.pdf", "\xEF\xBB\xBF\n%PDF-1.7 lead");
  i.http.script.push_back(pages("Lead"));
  c.ok(has(i.tool("read_file", "{\"path\":\"docs/lead.pdf\"}").output, "Lead"), "a few bytes before its head are allowed");
  // Nor is a file whose run fails bought at every read: two in one turn, and again in the next.
  const size_t failing = i.runs();
  why = failed("fails.pdf", noResult());
  i.http.script.push_back(noResult());
  for (int k = 0; k < 5; ++k) why = i.tool("read_file", "{\"path\":\"docs/fails.pdf\"}").error;
  c.ok(i.runs() - failing == 2 && has(why, "docs/fails.pdf: not read: the sandbox ended without a result") && !has(why, "Another read is another run"),
       "six reads in one turn are two runs: " + std::to_string(i.runs() - failing) + ", " + why);
  i.http.script.push_back(pages("It works now"));
  c.ok(has(i.turn("{\"path\":\"docs/fails.pdf\"}", "owner", "read_file"), "It works now") && i.runs() - failing == 3, "the next message may try again");
  i.put("docs", "half.pdf", "%PDF-1.7 half");
  i.http.script.push_back(ran({{"out.txt", "--- page 1 of 2 ---\nFirst\n"}}, "", -9));
  const o::ToolResult r = i.tool("read_file", "{\"path\":\"docs/half.pdf\"}");
  c.ok(has(r.output, "First") && has(r.output, "its last pages are not in it"), "a run that was killed half way shows what it had, and says so: " + r.output);
}
// Why a PDF is closed, in every state: the reason and no run.
void readsClosed(ndtest::Ctx& c, Inst& i) {
  o::installSpendFreeze(+[] { return true; });
  i.put("docs", "limit.pdf", "%PDF-1.7 limit");
  std::string why = i.tool("read_file", "{\"path\":\"docs/limit.pdf\"}").error;
  c.ok(has(why, "docs/limit.pdf: a PDF, not read here: spend ceiling") && !has(why, "agent_start"), "at the monthly limit: " + why);
  o::installSpendFreeze(nullptr);
  i.list(200, listOf(kOthersRows));
  why = i.tool("read_file", "{\"path\":\"docs/limit.pdf\"}").error;
  c.ok(has(why, "doesn't offer code runs") && has(why, "agent_start") && has(why, "at its own cost"), "a key without runs: " + why);
  c.ok(has(i.tool("read_file", "{\"path\":\"docs/slow.pdf\"}").output, "Slow"), "a text that was paid for is still read");
}
void readsBeforeThePrice(ndtest::Ctx& c) {
  Inst fresh("hm-g2");
  fresh.list(200, listOf(kCode));
  fresh.put("inbox", "a.pdf", "%PDF-1.7 a");
  std::string why = fresh.tool("read_file", "{\"path\":\"inbox/a.pdf\"}").error;
  c.ok(has(why, "the owner is told its price first"), "before its price was told: " + why);
  o::Principal ana;
  ana.ns = "4001";
  ana.role = o::Role::User;
  fresh.put("notes", "ana.pdf", "%PDF-1.7 ana", "4001");
  const o::ToolResult r = fresh.tool("read_file", "{\"path\":\"notes/ana.pdf\"}", ana);
  c.ok(!r.success && r.code == o::kToolCodeAccount && has(r.output, "notes/ana.pdf: a PDF, not read here now") && !has(r.output, "price"),
       "another person reads that it is closed, and nothing of the account: " + r.output);
  Inst none("hm-g3", "ANTHROPIC_API_KEY");
  none.put("inbox", "a.pdf", "%PDF-1.7 a");
  why = none.tool("read_file", "{\"path\":\"inbox/a.pdf\"}").error;
  c.ok(has(why, "no Cumulo key") && has(why, "agent_start"), "without the key: " + why);
}
void caseRead(ndtest::Ctx& c) {
  std::printf("  (g) read_file on documents\n");
  Inst i("hm-g");
  i.put("inbox", "plan.docx", ndtest::wordFile("The first line</w:t></w:r></w:p><w:p><w:r><w:t>The second line"));
  i.put("inbox", "broken.xlsx", "no zip at all");
  i.put("inbox", "offer.pdf", "%PDF-1.7 offer");
  i.put("inbox", "scan.pdf", "%PDF-1.7 scan");
  readsWords(c, i);
  readsPdf(c, i);
  readsNoPdf(c, i);
  const size_t before = i.runs();
  for (int round = 0; round < 2; ++round)
    for (int k = 0; k < 20; ++k) {
      const std::string name = "d" + std::to_string(k) + ".pdf";
      if (!round) i.put("many", name, "%PDF-1.7 " + name), i.http.script.push_back(pages(name));
      (void)i.tool("read_file", "{\"path\":\"many/" + name + "\"}");
    }
  c.eqi(long(i.runs() - before), 20, "twenty PDFs read twice in turn are twenty runs");
  o::Principal ana;
  ana.ns = "4001";
  ana.role = o::Role::User;
  const size_t asked = i.runs();
  c.ok(has(i.tool("read_file", "{\"path\":\"inbox/offer.pdf\"}", ana).error, "no file inbox/offer.pdf") && i.runs() == asked, "another person's file is none for a member, read before or not");
  readsClosed(c, i);
  readsBeforeThePrice(c);
}

// (h) The table. Each ability by the tool it is used with; "" has none and is told by its words alone.
struct Row {
  const char *ability, *tool, *words;
};
const Row kRows[] = {
    {"search", "web_search", "web search ("},
    {"pictures", "image_generate", "pictures ("},
    {"code", "run_code", "code in a sandbox, reading PDFs yourself ("},
    {"text PDFs", "pdf_write", ""},
    {"documents", "read_file", ""},
    {"saving files", "write_file", ""},
    {"voice notes", "", "voice notes ("},
};

void caseTable(ndtest::Ctx& c) {
  std::printf("  (h) every ability times every key\n");
  const std::string all = std::string(kOthersRows) + "," + kCode;
  struct Key {
    const char *name, *env;
    std::string list, why;   // why: what the line says of what is missing
  };
  const Key keys[] = {{"a Cumulo key that pays", "CUMULO_API_KEY", listOf(all), ""},
                      {"a Cumulo key without credit", "CUMULO_API_KEY", listOf(closed(all)), "(paused: Cumulo Nimbus is out of credit. Add credits "},
                      {"a Cumulo key, closed by Cumulo", "CUMULO_API_KEY", listOf(closed(all, "funding_cap_reached")), "(paused: its service is out of credit, at a limit or not answering)"},
                      {"no key", "", "", "key"}};
  for (const Key& k : keys) {
    Inst i(std::string("hm-h") + (k.list.empty() ? "n" : k.why.empty() ? "p" : "c"), k.env);
    if (!k.list.empty()) i.list(200, k.list), i.told();
    i.model.push(sp::say("Hello."));
    (void)i.host->say("owner", "Hi.", "web");
    const std::string asked = i.model.last().body;
    for (const Row& r : kRows) {
      const bool there = !*r.tool ? !has(asked, r.words) : (i.host->registry().has(r.tool) && i.host->registry().gateOpen(r.tool));
      const size_t at = *r.words ? asked.find(r.words) : std::string::npos;
      const bool line = at != std::string::npos && has(asked.substr(at, 200), k.why);
      const bool expect = k.why.empty() || !*r.words;
      c.ok(there == expect && line == !expect, std::string(r.ability) + " with " + k.name + ": " + (there ? "there" : "not there") + (line ? ", and told" : ""));
    }
    c.eqi((long)count(asked, "Not available on this Nimbus now"), !k.why.empty(), std::string(k.name) + ": one line, or none where all is there");
    c.eqi((long)count(asked, "send kind voice when the person asks for one"), k.why.empty(), "spoken replies are there from the start (E2-DAY1)");
  }
  const auto lineOf = [](Inst& i) {
    i.model.push(sp::say("Hello."));
    (void)i.host->say("owner", "Hi.", "web");
    const std::string asked = i.model.last().body;
    const size_t at = asked.find("code in a sandbox, reading PDFs yourself (");
    return at == std::string::npos ? std::string() : asked.substr(at, 130);
  };
  Inst untold("hm-hu"), unread("hm-hr");
  untold.list(200, listOf(all));
  std::string line = lineOf(untold);
  c.ok(has(line, "(not open yet: the owner is told its price first)"), "a price that was not told yet: " + line);
  line = lineOf(unread);
  c.ok(has(line, "(not open yet: Cumulo has not said"), "a list that was never read: " + line);
}

// (i)
void caseRoutine(ndtest::Ctx& c) {
  std::printf("  (i) a PDF in work that nobody wrote\n");
  setenv("NIMBUSD_TEST_CLOCK", "1", 1);
  nimbusd::HostedLoops loops;
  Inst i("hm-i");
  i.ready();
  nimbusd::HostedLoopHooks hooks;
  hooks.world = [] { return o::deliveryWorld("", "", ""); };
  hooks.fire = [&i](const o::LoopFireRequest& r) { return i.host->fire(r); };
  loops.begin(i.dir, hooks);
  i.loops = &loops;
  i.again();
  i.put("reports", "day.pdf", "%PDF-1.7 day");
  JsonDocument every;
  (void)deserializeJson(every, R"({"kind":"interval","every_seconds":300})");
  c.ok(loops.create("tips", "read the report", "owner", every.as<JsonObjectConst>(), false, false).ok, "a routine");
  std::string text;
  std::vector<o::LoopRecord> all;
  (void)nimbusd::fsutil::readFile(i.dir + "/loops.json", text);
  (void)o::loadLoops(text, all);
  for (const auto& l : all) (void)loops.approve(l.id);
  const uint64_t day = nimbusd::vclock::epoch() % 86400;
  nimbusd::vclock::advance(day <= 12 * 3600 ? 12 * 3600 - day : 86400 - (day - 12 * 3600));   // noon: no quiet hours
  loops.tick(false, nullptr);
  const auto fire = [&] {
    i.model.push(sp::call("read_file", "{\"path\":\"reports/day.pdf\"}"));
    i.model.push(sp::say("The report."));
    nimbusd::vclock::advance(400);
    loops.tick(false, nullptr);
    return i.model.requests().empty() ? std::string("no fire") : i.model.last().body;
  };
  std::string b = fire();
  c.ok(!loops.routineGrants() && i.runs() == 0 && heard().n == 0, "paid work in routines is off: no run is bought");
  c.ok(has(b, "reports/day.pdf: a PDF, not read here: ") && has(b, "paid work such as sub-agents or images are closed to it"), "and the routine reads why");
  i.http.script.push_back(pages("A report"));
  c.ok(has(i.tool("read_file", "{\"path\":\"reports/day.pdf\"}").output, "A report") && i.runs() == 1, "the owner's own turn buys it");
  c.ok(has(fire(), "A report") && i.runs() == 1, "and a text that is there is read by the routine too");
  loops.setRoutineGrants(true);
  i.put("reports", "day.pdf", "%PDF-1.7 next day");
  i.http.script.push_back(pages("The next report"));
  b = fire();
  c.ok(has(b, "The next report") && i.runs() == 2, "with the owner's switch on, the routine may buy it");
  for (const o::TurnClass cls : {o::TurnClass::Reminder, o::TurnClass::Wakeup}) {
    i.put("reports", "day.pdf", std::string("%PDF-1.7 ") + o::turnClassSlug(cls));
    o::schedule::ChatFire f;
    f.cls = cls;
    f.text = "read the report";
    i.model.push(sp::call("read_file", "{\"path\":\"reports/day.pdf\"}"));
    i.model.push(sp::say("No."));
    (void)i.host->chatFireTurn(*i.host->binding(), "owner", f, false);
    c.ok(i.runs() == 2 && has(i.model.last().body, "a PDF, not read here: "), std::string("none in a ") + o::turnClassSlug(cls) + ", whose class has no paid work");
  }
  i.eng->stop();
  i.host.reset();   // before its routines
}

}  // namespace

int main() {
  ndtest::Ctx c;
  c.suite = "what a hosted Nimbus makes and reads";
  std::printf("=== %s ===\n", c.suite);
  caseTold(c);
  caseWeb(c);
  caseRefusals(c);
  caseOthers(c);
  caseFails(c);
  casePdf(c);
  caseRead(c);
  caseTable(c);
  caseRoutine(c);
  std::printf("\n%d checks, %d failures\n", c.checks, c.failures);
  std::printf("%s\n", c.failures ? "FAILED" : "PASSED");
  return c.failures ? 1 : 0;
}

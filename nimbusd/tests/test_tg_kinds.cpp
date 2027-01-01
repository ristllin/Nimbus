// test_tg_kinds - every kind of thing a person can send over Telegram, on a hosted Nimbus (lane E2-IN1): from Telegram's own
// JSON through the parser and the router the daemon runs (tg_inbound.h) to what the assistant and the person read. The
// board's walk over the same samples is test/test_tg_kinds; both ask one table (lib/core orch_tg_kinds.cpp).
#include <cstdio>
#include <string>
#include <vector>

#include "../../test/support/tg_kind_samples.h"
#include "hosted_photos.h"
#include "test_util.h"
#include "tg_inbound.h"
#include "waiting_messages.h"

using namespace nimbusd;
using nimbus::tg::Arrives;
using nimbus::tg::Side;
using tgsamples::Kind;
using tgsamples::kSamples;
using tgsamples::parsed;
using tgsamples::Sample;
using tgsamples::update;

namespace {

bool has(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

struct Bot {
  std::vector<std::string> turns, lines, kept;
  std::vector<std::vector<PhotoIn>> items;
  int fetched = 0;
  TgInboundIo io;
  TgRouteStats st;
  Bot() {
    io.turn = [this](const std::string&, const std::string& t) { turns.push_back(t); };
    io.send = [this](const std::string&, const std::string& t) { lines.push_back(t); };
    io.keepLine = [this](const std::string&, const std::string& t) { kept.push_back(t); };
    io.photoTurn = [this](const std::string&, const std::string& t, const std::vector<PhotoIn>& p) {
      turns.push_back(t);
      items.push_back(p);
    };
    io.fetchFile = io.fetchVoice = io.fetchDoc = [this](const std::string& id, std::string& b, std::string&) { return ++fetched, b = "bytes of " + id, true; };
  }
  void run(const std::vector<nimbus::tg::Update>& ups) {
    for (size_t i = 0, last = 0; i < ups.size(); i = last + 1) {
      last = lastOfMessage(ups, i);
      serveOne(ups, i, last, io, st);
    }
  }
};

void everyKindAlone(ndtest::Ctx& c) {
  std::printf("  -- every kind, alone and with words --\n");
  for (const Sample& s : kSamples) {
    const auto alone = parsed(update(7, s.fields));
    const Arrives how = nimbus::tg::arrives(Side::Hosted, alone.at(0).attachment);
    const bool told = how == Arrives::Told, word = how == Arrives::Words;
    const std::string name = s.name;
    Bot b;
    b.run(alone);
    c.eqi((long)b.turns.size(), told ? 0 : 1, name + ": a turn, unless nobody reads it");
    c.eqi((long)b.lines.size(), told ? 1 : 0, name + ": then its sender reads so");
    c.ok(b.kept == b.lines, name + ": and the conversation keeps that line");
    if (word) c.eq(b.turns.at(0), s.reads, name + ": its words");
    if (told) c.ok(has(b.lines.at(0), nimbus::tg::kindRow(s.kind).a), name + ": the line names it: " + b.lines.at(0));
    if (word) continue;
    Bot w;
    w.run(parsed(update(7, s.fields, ",\"caption\":\"what is this?\"")));
    c.eqi((long)w.turns.size(), 1, name + " with words: they are answered");
    c.ok(w.kept.empty(), name + " with words: the turn tells it, no line is kept beside it");
    if (!told) continue;
    c.ok(w.lines == b.lines, name + " with words: the sender reads the same line");
    c.ok(has(w.turns.at(0), "what is this?\n\n[") && has(w.turns[0], std::string("[") + nimbus::tg::kindRow(s.kind).word + "] (it came with this message") &&
             has(w.turns[0], "nothing of it reached the assistant"),
         name + " with words: the assistant is told what came: " + w.turns[0]);
  }
}

void anImageFileIsAPhoto(ndtest::Ctx& c) {
  Bot b;
  b.run(parsed(update(7, R"("document":{"file_id":"D","file_name":"a.png","mime_type":"image/png"})")));
  c.ok(b.turns.size() == 1 && b.lines.empty() && b.items.size() == 1 && b.items[0][0].told == Kind::None, "an image sent as a file is a photo");
}

void albums(ndtest::Ctx& c) {
  std::printf("  -- an album counts and names what is not read --\n");
  const std::string g = ",\"media_group_id\":\"9\"", photo = kSamples[(int)Kind::Photo].fields, video = kSamples[(int)Kind::Video].fields;
  Bot b;
  b.run(parsed(update(1, video, g) + "," + update(2, photo, g + ",\"caption\":\"the day\"") + "," + update(3, photo, g) + "," + update(4, photo)));
  c.eqi((long)b.turns.size(), 2, "the album is one turn, the photo after it another");
  c.ok(b.items.at(0).size() == 3 && b.items[0][0].told == Kind::Video && b.items[0][1].bytes && b.items[0][2].bytes, "three items, the first a video");
  c.eq(b.turns.at(0), "the day", "its caption");
  c.ok(b.lines.size() == 1 && b.kept.empty(), "one line to the sender");

  const std::string dir = ndtest::scratchDir("tgk-a");
  ndtest::rmTree(dir);
  nimbus::orch::RowTextOverlay overlay;
  HostedPhotos photos(dir + "/blobs", dir + "/overlay", &overlay, {});
  const std::string text = photos.offerTurn("123", "Ana", b.turns[0], b.items[0]);
  c.ok(has(text, "[video 1/3] (it came with this message") && has(text, "[image 2/3") && has(text, "[image 3/3"), "the assistant reads all three in order: " + text);

  Bot only;
  only.run(parsed(update(1, video, g + ",\"caption\":\"the day\"") + "," + update(2, kSamples[(int)Kind::Document].fields, g)));
  c.ok(only.turns.size() == 1 && only.turns[0] == "the day" && only.items.size() == 1 && only.items[0].size() == 2 && only.items[0][1].isFile(),
       "a video and a file: the file is an item of the turn");
  c.ok(only.lines.size() == 1 && has(only.lines[0], "a video") && !has(only.lines[0], "a file"), "its sender hears of the video alone: " + only.lines.at(0));
  Bot none;
  none.run(parsed(update(1, video, g + ",\"caption\":\"the day\"") + "," + update(2, kSamples[(int)Kind::Contact].fields, g)));
  c.ok(none.turns.size() <= 2, "an album nobody reads");
  ndtest::rmTree(dir);
}

// A document from Telegram into Files when its turn starts, and what the assistant reads of it (lane E2-HAB1).
struct Kept {
  std::string dir = ndtest::scratchDir("tgk-d");
  nimbus::orch::RowTextOverlay overlay;
  std::vector<std::string> stored;
  std::string refuse;   // why the store takes nothing
  bool readsPdf = false;
  std::unique_ptr<HostedPhotos> photos;
  Kept() {
    ndtest::rmTree(dir);
    HostedPhotos::Hooks h;
    h.storeFile = [this](const std::string& chat, const std::string& p, const std::string& n, const std::string& bytes, std::string& err) {
      if (!refuse.empty()) return err = refuse, false;
      return stored.push_back(chat + " " + p + "/" + n + " " + bytes), true;
    };
    h.readsPdf = [this] { return readsPdf; };
    photos.reset(new HostedPhotos(dir + "/blobs", dir + "/overlay", &overlay, h));
  }
  ~Kept() { ndtest::rmTree(dir); }
  std::string read(const Bot& b) { return photos->offerTurn("123", "Ana", b.turns.at(0), b.items.at(0)); }
};

// A waiting document is kept over a restart, with its bytes and its name.
void documentOverARestart(ndtest::Ctx& c, const Bot& b) {
  const std::string dir = ndtest::scratchDir("tgk-e");
  ndtest::rmTree(dir);
  {
    WaitingMessages w;
    w.setDir(dir + "/waiting");
    WaitingMessage m;
    m.chat = "123";
    m.photos = b.items.at(0);
    c.ok(!w.add(m, 1).empty(), "a waiting document is kept");
  }
  WaitingMessages next;
  next.setDir(dir + "/waiting");
  const auto left = next.takeLeft();
  c.ok(left.size() == 1 && left[0].photos.size() == 1 && left[0].photos[0].isFile() && left[0].photos[0].called == "The plan.docx" &&
           left[0].photos[0].bytes && *left[0].photos[0].bytes == "bytes of D",
       "and read back whole");
  ndtest::rmTree(dir);
}

void documents(ndtest::Ctx& c) {
  std::printf("  -- a document is stored and named --\n");
  const auto doc = [](const std::string& name, const std::string& mime, const std::string& more = "") {
    return parsed(update(7, "\"document\":{\"file_id\":\"D\",\"file_name\":\"" + name + "\",\"mime_type\":\"" + mime + "\"" + more + "}", ",\"caption\":\"what is this?\""));
  };
  const char* const word = "application/vnd.openxmlformats-officedocument.wordprocessingml.document";
  Bot b;
  b.run(doc("The plan.docx", word));
  Kept k;
  std::string text = k.read(b);
  c.ok(b.turns.size() == 1 && b.lines.empty() && b.fetched == 1, "one turn, no line of refusal, one download");
  c.ok(k.stored.size() == 1 && has(k.stored[0], "123 inbox/") && has(k.stored[0], ".docx bytes of D"), "stored in the inbox as its sender's: " + (k.stored.empty() ? "" : k.stored[0]));
  c.ok(has(text, "what is this?") && has(text, "inbox/") && has(text, "The plan.docx"), "the assistant reads where it is and what it was called: " + text);
  const std::string first = k.stored.at(0);
  text = k.read(b);
  c.eq(k.stored.at(1), first, "the same message again after a restart: the same file");

  Bot pdf;
  pdf.run(doc("a.pdf", "application/pdf"));
  Kept p;
  c.ok(has(p.read(pdf), nimbus::net::kInboxPdfNotRead), "a PDF nobody can read here: the line says so");
  p.readsPdf = true;
  c.ok(!has(p.read(pdf), nimbus::net::kInboxPdfNotRead), "where read_file reads one, it does not");

  Bot big;
  big.run(doc("film.zip", "application/zip", ",\"file_size\":9000000"));
  Kept g;
  text = g.read(big);
  c.ok(big.fetched == 0 && g.stored.empty() && has(text, "larger than 2 MB"), "over the limit: not downloaded, and the assistant reads why: " + text);

  Bot lost;
  lost.io.fetchDoc = [](const std::string&, std::string&, std::string& why) { return why = "the download failed", false; };
  lost.run(doc("a.csv", "text/csv"));
  Kept l;
  text = l.read(lost);
  c.ok(l.stored.empty() && has(text, "the download failed"), "a download that failed: " + text);
  Kept full;
  full.refuse = "file store full";
  text = full.read(b);
  c.ok(has(text, "file store full") && !has(text, "inbox/"), "a store that takes nothing: no path is named: " + text);
  documentOverARestart(c, b);
}

void replies(ndtest::Ctx& c) {
  std::printf("  -- a reply says what it replies to --\n");
  Bot b;
  const auto first = parsed(update(4, kSamples[(int)Kind::Photo].fields));
  b.run(first);
  const std::string to = ",\"reply_to_message\":{\"message_id\":4,\"from\":{\"id\":123,\"first_name\":\"Ana\"},\"photo\":[{\"file_id\":\"P\"}]}";
  b.run(parsed(update(5, "\"text\":\"what brand is it?\"", to)));
  c.eq(b.turns.at(1), "[In reply to the sender's own message, a photo (ref=" + nimbus::orch::blobHash("bytes of P") + ")]\nwhat brand is it?", "a photo by its ref");
  b.run(parsed(update(6, kSamples[(int)Kind::Voice].fields, to)));
  const std::shared_ptr<const VoiceNote> note = b.items.back().at(0).note;
  c.ok(note && has(voiceWords(*note, "and this?"), "a photo (ref=") && has(voiceWords(*note, "and this?"), "]\nand this?"), "a voice note too");
  Bot e1;
  e1.io.forwardsAsData = false;
  e1.run(parsed(update(5, "\"text\":\"what brand is it?\"", to)));
  c.eq(e1.turns.at(0), "what brand is it?", "the earlier engine's words are as they were");

  // Kept over a restart: what an album's item was, and what the note replied to.
  const std::string dir = ndtest::scratchDir("tgk-w");
  ndtest::rmTree(dir);
  {
    WaitingMessages w;
    w.setDir(dir + "/waiting");
    WaitingMessage m;
    m.chat = "123";
    m.photos = b.items.back();
    m.photos.emplace_back();
    m.photos.back().told = Kind::Video;
    c.ok(!w.add(m, 1).empty(), "a waiting message is kept");
  }
  WaitingMessages next;
  next.setDir(dir + "/waiting");
  const auto left = next.takeLeft();
  c.ok(left.size() == 1 && left[0].photos.size() == 2 && left[0].photos[0].note && left[0].photos[0].note->before == note->before &&
           left[0].photos[0].told == Kind::None && left[0].photos[1].told == Kind::Video,
       "and read back whole");
  ndtest::rmTree(dir);
}

// E2-HST1's rule, also when the note never arrived and its caption is all there is.
void noCommandBesideANote(ndtest::Ctx& c) {
  std::printf("  -- a caption that begins with a slash, beside a voice note that did not arrive --\n");
  const std::string note = kSamples[(int)Kind::Voice].fields;
  for (const char* words : {"/compact", "/clear yes", "/budget all 500"}) {
    Bot b;
    b.io.fetchVoice = [](const std::string&, std::string&, std::string& why) { return why = "the download failed", false; };
    b.run(parsed(update(7, note, std::string(",\"caption\":\"") + words + "\"")));
    c.ok(b.turns.size() == 1 && !nimbus::orch::isCommandText(b.turns[0]), std::string(words) + ": is no command: " + (b.turns.empty() ? "no turn" : b.turns[0]));
    c.ok(b.turns.size() == 1 && has(b.turns[0], std::string("\n\n") + words) && has(b.turns[0], "[voice note] ("), std::string(words) + ": the assistant reads it, and that the note is missing");
    c.ok(b.lines == std::vector<std::string>{kVoiceNotReceived}, std::string(words) + ": its sender is asked for the note again");
  }
}

void silent(ndtest::Ctx& c) {
  Bot b;
  b.run(parsed(update(7, R"("new_chat_title":"Us")") + "," + update(8, R"("pinned_message":{"message_id":3,"text":"pin"})")));
  c.ok(b.turns.empty() && b.lines.empty(), "a group's service messages stay silent");
}

}  // namespace

int main() {
  ndtest::Ctx c;
  c.suite = "every kind of Telegram message";
  std::printf("=== %s ===\n", c.suite);
  everyKindAlone(c);
  anImageFileIsAPhoto(c);
  albums(c);
  documents(c);
  replies(c);
  noCommandBesideANote(c);
  silent(c);
  std::printf("\n%d checks, %d failures\n", c.checks, c.failures);
  std::printf("%s\n", c.failures ? "FAILED" : "PASSED");
  return c.failures ? 1 : 0;
}

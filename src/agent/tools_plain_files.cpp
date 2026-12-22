#include "tools_plain_files.h"

#include <algorithm>
#include <string>

#include "nimbus/orch/path_rules.h"   // storePathFor, pathRuleFor - engine 2's path rule
#include "nimbus/orch/tool_gates.h"   // kGatedTools - engine 1's image gate line (G97)

#ifdef ARDUINO
#include "../sfx/music.h"        // playTool, pauseTool, stopTool - media.*
#include "adapters/image_gen.h"   // imagegen::available - the image gate (G97)
#include "files_subsystem.h"     // statTool, shareTool, fetchTool, imageTool
#include "nimbus/harness/turn_memory.h"   // PsramFirstScope
#include "pdf_tool.h"            // writeTool - files.pdf
#endif

// tools_plain_files - see the header. Engine 2 only (tools/engine/engine2_only.txt). The literals in
// namespace tool_descriptions and tool_results are model text, catalogued by
// tools/release_gate/gen_model_text_catalog.py (coverage/PROMPT-CHANGES.md PC-0240, PC-0241).
namespace agent::plainfiles {

namespace orch = nimbus::orch;
using ArduinoJson::JsonDocument;
using ArduinoJson::JsonObjectConst;

namespace tool_descriptions {
struct Decl {
  const char* description;
  const char* schema;
};
const Decl kImage = {
    "Generate an image from a text prompt and store it as a PNG; path (project/name) and "
    "model are optional, describe true also says what it shows. Returns the stored path.",
    R"({"type":"object","properties":{"prompt":{"type":"string"},"path":{"type":"string"},"size":{"type":"string"},"quality":{"type":"string","enum":["low","medium","high"]},"model":{"type":"string"},"describe":{"type":"boolean"}},"required":["prompt"]})"};
const char kImageOwner[] = " Needs an OpenAI key.";   // whose key it is, a guest's assistant is not told (item 41)
const Decl kPdf = {
    "Write a PDF at path (project/name) from a title and text in light Markdown (# headings, - bullets, | table "
    "| rows |); text and tables only. Returns the stored path.",
    R"({"type":"object","properties":{"path":{"type":"string"},"title":{"type":"string"},"text":{"type":"string"}},"required":["path","text"]})"};
const Decl kShare = {
    "Share one of your files read-only with everyone who uses this device, or stop (share false).",
    R"({"type":"object","properties":{"path":{"type":"string"},"share":{"type":"boolean"}},"required":["path"]})"};
const Decl kStat = {"A stored file's facts: size, kind, created time.",
                    R"({"type":"object","properties":{"path":{"type":"string"}},"required":["path"]})"};
const Decl kFetch = {
    "Download an https URL into path (project/name) in the background, under the owner's download setting (it "
    "may wait for the owner's approval).",
    R"({"type":"object","properties":{"url":{"type":"string"},"path":{"type":"string"}},"required":["url","path"]})"};
const Decl kPlay = {
    "Play audio on the speaker: track is a /music name or a stored file's path (project/name, WAV or MP3); none "
    "plays every /music track; queue true adds it after the current one.",
    R"({"type":"object","properties":{"track":{"type":"string"},"queue":{"type":"boolean"}}})"};
const Decl kPause = {"Pause the music.", R"({"type":"object","properties":{}})"};
const Decl kStop = {"Stop the music and clear the queue.", R"({"type":"object","properties":{}})"};
const Decl kList = {"List the /music tracks, the stored audio files (files) and the player's state.",
                    R"({"type":"object","properties":{}})"};
}  // namespace tool_descriptions

namespace tool_results {
const char kNotAPath[] = " is not a path (project/name)";
const char kReadOnly[] = " is read-only here";
const char kPdfNoCard[] = "no memory card is answering: the device cannot keep a PDF";   // E2-B4; engine 1's pdf_tool.cpp unchanged
// E2-OWN1 (B2a): media_play's refusals: "not played: no such file: <path> (the device plays WAV or MP3)" or "not
// played: <path> is not WAV or MP3 audio" (a header the device's decoders do not read).
const char kNotPlayed[] = "not played: ";
const char kNoSuchFile[] = "no such file: ";
const char kNotAudio[] = " is not WAV or MP3 audio";
const char kFormats[] = " (the device plays WAV or MP3)";
// Engine 1's handlers name their own tools in a few lines; engine 2 names its tools.
const char* const kNames[][2] = {
    {"files.list", "list_files"},
    {"files.pdf", "pdf_write"},
    {"files.send", "send"},
    {"image.generate", "image_generate"},
};
}  // namespace tool_results

namespace {

namespace td = tool_descriptions;
namespace tr = tool_results;

// Argument and field names (engine 1's and engine 2's), not text a model reads as a sentence.
constexpr char kPath[] = "path";
constexpr char kProject[] = "project";
constexpr char kName[] = "name";

std::string str(JsonObjectConst a, const char* k) { return a[k].is<const char*>() ? a[k].as<const char*>() : ""; }

void rename(std::string& text) {
  for (const auto& n : tr::kNames) {
    const std::string from = n[0], to = n[1];
    for (size_t at = text.find(from); at != std::string::npos; at = text.find(from, at + to.size()))
      text.replace(at, from.size(), to);
  }
}

orch::ToolResult renamed(orch::ToolResult r) {
  rename(r.output);
  rename(r.error);
  return r;
}

// path -> engine 1's {project, name} in `out`. A path that cannot be one, or (for a write) one the file
// tools may not write, is one true line in `err`.
bool splitPath(const std::string& path, bool write, JsonDocument& out, std::string& err) {
  const orch::StorePath sp = orch::storePathFor(path);
  if (!sp.ok()) return (err = path + tr::kNotAPath).empty();
  if (write && !orch::pathRuleFor(sp.project, sp.name).writable) return (err = sp.str() + tr::kReadOnly).empty();
  out[kProject] = sp.project;
  out[kName] = sp.name;
  return true;
}

using Map = bool (*)(JsonObjectConst in, JsonDocument& out, std::string& err);

// Engine 1's handler `old` behind engine 2's arguments: `map` turns them into engine 1's, then the answer
// names engine 2's tools.
orch::ToolHandler bound(const orch::ToolHandler& old, Map map) {
  return [old, map](JsonObjectConst a, const orch::Principal& who) {
#ifdef ARDUINO
    const PsramFirstScope psram;
#endif
    JsonDocument args;
    args.to<ArduinoJson::JsonObject>();
    std::string err;
    if (!map(a, args, err)) return orch::ToolResult::fail(err);
    return renamed(old(args.as<JsonObjectConst>(), who));
  };
}

bool mapStat(JsonObjectConst a, JsonDocument& o, std::string& err) { return splitPath(str(a, kPath), false, o, err); }

bool mapShare(JsonObjectConst a, JsonDocument& o, std::string& err) {
  if (!splitPath(str(a, kPath), false, o, err)) return false;
  if (a["share"].is<bool>()) o["share"] = a["share"].as<bool>();
  return true;
}

bool mapFetch(JsonObjectConst a, JsonDocument& o, std::string& err) {
  o["url"] = str(a, "url");
  return splitPath(str(a, kPath), true, o, err);
}

bool mapPdf(JsonObjectConst a, JsonDocument& o, std::string& err) {
  o["title"] = str(a, "title");
  o["text"] = str(a, "text");
  return splitPath(str(a, kPath), true, o, err);
}

// The path is optional: without one engine 1 names the file from the prompt under images/.
bool mapImage(JsonObjectConst a, JsonDocument& o, std::string& err) {
  for (const char* k : {"prompt", "size", "quality", "model"})
    if (!str(a, k).empty()) o[k] = str(a, k);
  static const char kDescribe[] = "describe";   // G97: engine 1's read-back
  if (a[kDescribe].is<bool>()) o[kDescribe] = a[kDescribe].as<bool>();
  const std::string path = str(a, kPath);
  return path.empty() || splitPath(path, true, o, err);
}

bool mapNone(JsonObjectConst, JsonDocument&, std::string&) { return true; }

// E2-OWN1 (B2a): media_play over engine 1's player. A track with '/' is a stored file's path, played from the store
// when the device decodes it; a bare name is a track of the music folder, played only when it is there. Anything else
// is refused with its reason, never answered "playing".
orch::ToolHandler playHandler(const OldHandlers& old) {
  return [old](JsonObjectConst a, const orch::Principal& who) {
    const std::string track = str(a, "track");
    JsonDocument args;
    args.to<ArduinoJson::JsonObject>();
    if (!track.empty()) {
      std::string playAt = track;
      if (track.find('/') != std::string::npos && old.storedAudio) {
        const orch::StorePath sp = orch::storePathFor(track);
        const StoredAudio s = sp.ok() ? old.storedAudio(sp.project, sp.name, who) : StoredAudio();
        if (s.kind == StoredAudio::Missing)
          return orch::ToolResult::fail(std::string(tr::kNotPlayed) + tr::kNoSuchFile + track + tr::kFormats);
        if (s.kind == StoredAudio::NotAudio) return orch::ToolResult::fail(tr::kNotPlayed + track + tr::kNotAudio);
        playAt = s.abs;
      } else if (old.inMusic && !old.inMusic(track)) {
        return orch::ToolResult::fail(std::string(tr::kNotPlayed) + tr::kNoSuchFile + track + tr::kFormats);
      }
      args[kPath] = playAt;
    }
    if (a["queue"].is<bool>()) args["queue"] = a["queue"].as<bool>();
    return renamed(old.play(args.as<JsonObjectConst>(), who));
  };
}

// E2-OWN1 (B2a): media_list's answer with the store's audio files the caller may read beside the music folder's.
orch::ToolHandler listHandler(const OldHandlers& old) {
  return [old](JsonObjectConst a, const orch::Principal& who) {
    orch::ToolResult r = old.list(a, who);
    if (!r.success || !old.audioFiles) return r;
    JsonDocument d;
    if (deserializeJson(d, r.output)) return r;
    JsonArray files = d["files"].to<JsonArray>();
    for (const std::string& f : old.audioFiles(who)) files.add(f);
    r.output.clear();
    serializeJson(d, r.output);
    return r;
  };
}

}  // namespace

// The names are literals here: the class, access-rule and taint tests read registrations from the source.
void registerTools(orch::ToolRegistry& reg, const OldHandlers& old) {
  if (old.image)
    reg.add("image_generate", td::kImage.description, bound(old.image, mapImage), td::kImage.schema, td::kImageOwner);
  if (old.pdf) reg.add("pdf_write", td::kPdf.description, bound(old.pdf, mapPdf), td::kPdf.schema);
  if (old.share) reg.add("share_file", td::kShare.description, bound(old.share, mapShare), td::kShare.schema);
  if (old.stat) reg.add("file_stat", td::kStat.description, bound(old.stat, mapStat), td::kStat.schema);
  if (old.fetch) reg.add("fetch_url", td::kFetch.description, bound(old.fetch, mapFetch), td::kFetch.schema);
  if (old.play) reg.add("media_play", td::kPlay.description, playHandler(old), td::kPlay.schema);
  if (old.pause) reg.add("media_pause", td::kPause.description, bound(old.pause, mapNone), td::kPause.schema);
  if (old.stop) reg.add("media_stop", td::kStop.description, bound(old.stop, mapNone), td::kStop.schema);
  if (old.list) reg.add("media_list", td::kList.description, listHandler(old), td::kList.schema);
  // G97: hidden while it cannot work, refused with engine 1's line (tool_gates.h, pdf_tool.cpp).
  if (old.image && old.imageOpen)   // a key of the owner's (E2-FIX610)
    reg.setGate("image_generate", old.imageOpen, nimbus::orch::kGatedTools[1].refusal, nimbus::orch::kToolCodeAccount);
  if (old.pdf && old.pdfOpen) reg.setGate("pdf_write", old.pdfOpen, tool_results::kPdfNoCard);
}

#ifdef ARDUINO
void registerDevice(orch::ToolRegistry& reg) {
  OldHandlers h;
  h.stat = files::statTool;
  h.share = files::shareTool;
  h.fetch = files::fetchTool;
  h.pdf = pdf_tool::writeTool;
  h.image = files::imageTool;
  // E2-OWN1 (B2a): a stored file resolved by storedAudio below plays by its store path; a /music track by name.
  h.play = [](JsonObjectConst a, const orch::Principal& who) {
    const std::string p = str(a, kPath);
    if (nimbus::orch::validStoreTrack(p.c_str())) return music::playStored(p, a["queue"] | false);
    return music::playTool(a, who);
  };
  h.storedAudio = [](const std::string& project, const std::string& name, const orch::Principal& who) {
    StoredAudio s;
    s.abs = files::readablePath(project, name, who);
    if (s.abs.empty()) return s;
    const nimbus::orch::MediaFormat f = music::sniffFile(s.abs);
    s.kind = f == nimbus::orch::MediaFormat::Wav || f == nimbus::orch::MediaFormat::Mp3 ? StoredAudio::Playable
                                                                                       : StoredAudio::NotAudio;
    return s;
  };
  h.inMusic = [](const std::string& n) {
    const std::vector<std::string> t = music::listMusicDir();
    return std::find(t.begin(), t.end(), n) != t.end();
  };
  h.audioFiles = [](const orch::Principal& who) { return files::audioFiles(who, 24); };
  h.pause = music::pauseTool;
  h.stop = music::stopTool;
  h.list = music::listTool;
  h.imageOpen = [] { return agent::imagegen::available(); };
  h.pdfOpen = [] { return files::available(); };
  registerTools(reg, h);
}
#endif

}  // namespace agent::plainfiles

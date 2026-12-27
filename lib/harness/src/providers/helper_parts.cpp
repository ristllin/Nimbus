#include "helper_parts.h"

#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
#include <algorithm>

#include "image_parts.h"   // kOpenAIDetail - the head's
#include "nimbus/harness/log.h"
#include "nimbus/harness/output_caps.h"
#include "nimbus/harness/plain/helper_files.h"
#include "nimbus/harness/plain/texts.h"
#include "nimbus/orch/file_aids.h"   // join
#include "nimbus/orch/request_budget.h"   // roundOverheadMs
#include "wire.h"

namespace agent {
namespace providers {
namespace helperparts {

namespace {

namespace tr = plain::texts::tool_results;
using nimbus::orch::aids::detail::join;
using plain::HelperFile;

constexpr char kPdfMime[] = "application/pdf";

void putText(ArduinoJson::JsonArray parts, const std::string& text, Wire w) {
  ArduinoJson::JsonObject t = parts.add<ArduinoJson::JsonObject>();
  t["type"] = w == Wire::Responses ? "input_text" : "text";
  wire::putFieldStr(t["text"], text, "the sub-agent task");
}

std::string dataUrl(const char* mime, const std::string& mark) { return join({"data:", mime, ";base64,", mark}); }

void putAnthropic(ArduinoJson::JsonObject p, const HelperFile& f, const std::string& mark) {
  const bool image = f.kind == HelperFile::Kind::Image;
  p["type"] = image ? "image" : "document";
  ArduinoJson::JsonObject source = p["source"].to<ArduinoJson::JsonObject>();
  source["type"] = "base64";
  source["media_type"] = image ? f.mime : kPdfMime;
  source["data"] = mark;
}

void putPhoto(ArduinoJson::JsonObject p, const HelperFile& f, const std::string& mark, Wire w) {
  const std::string url = dataUrl(f.mime, mark);
  p["type"] = w == Wire::Responses ? "input_image" : "image_url";
  if (w == Wire::Chat) p["image_url"]["url"] = url;
  else p["image_url"] = url;
  if (w == Wire::Responses) p["detail"] = imageparts::kOpenAIDetail;
}

void putPdf(ArduinoJson::JsonObject p, const HelperFile& f, const std::string& mark, Wire w) {
  const std::string name = f.name.substr(f.name.rfind('/') + 1), url = dataUrl(kPdfMime, mark);
  if (w == Wire::Conversations) {
    p["type"] = "document_url";
    p["document_url"] = url;
    p["document_name"] = name;
    return;
  }
  p["type"] = w == Wire::Responses ? "input_file" : "file";
  ArduinoJson::JsonObject at = w == Wire::Responses ? p : p["file"].to<ArduinoJson::JsonObject>();
  at["filename"] = name;
  at["file_data"] = url;
}

void putFile(ArduinoJson::JsonArray parts, const HelperFile& f, const std::string& mark, Wire w) {
  putText(parts, join({tr::kBriefFile, f.name, tr::kBriefPartEnd}), w);
  ArduinoJson::JsonObject p = parts.add<ArduinoJson::JsonObject>();
  if (w == Wire::Anthropic) putAnthropic(p, f, mark);
  else if (f.kind == HelperFile::Kind::Image) putPhoto(p, f, mark, w);
  else putPdf(p, f, mark, w);
}

}  // namespace

bool parted(const Directive& d) { return d.files && d.files->media(); }

void putParts(ArduinoJson::JsonArray parts, const Directive& d, const std::string& brief, Wire w) {
  for (size_t i = 0; d.files && i < d.files->files.size(); ++i)
    if (d.files->files[i].media()) putFile(parts, d.files->files[i], d.files->mark(i), w);
  putText(parts, brief, w);
}

void putContent(ArduinoJson::JsonObject message, const Directive& d, const std::string& brief, Wire w) {
  if (parted(d)) putParts(message["content"].to<ArduinoJson::JsonArray>(), d, brief, w);
  else wire::putFieldStr(message["content"], brief, "the sub-agent task");
}

bool splice(std::string& body, const Directive& d, BodySplices& out) {
  out.clear();
  if (!d.files || d.files->files.empty()) return true;
  std::string cut;
  cut.reserve(body.size());
  size_t from = 0;
  for (const bool media : {true, false})   // as putParts writes them: the photos and PDFs, then the brief with its texts
    for (size_t i = 0; i < d.files->files.size(); ++i) {
      const HelperFile& f = d.files->files[i];
      if (f.media() != media) continue;
      const std::string mark = d.files->mark(i);
      const size_t at = body.find(mark, from);
      if (at == std::string::npos || !f.bytes) {
        hlog::logf("wire: file %u of a sub-agent is missing from its request", (unsigned)i);
        return false;
      }
      cut.append(body, from, at - from);
      out.push_back(BodySplice{cut.size(), f.bytes.get(), f.len, media});
      from = at + mark.size();
    }
  cut.append(body, from, std::string::npos);
  body.swap(cut);
  return true;
}

size_t requestChars(const std::string& body, const BodySplices& splices) {
  size_t n = body.size();
  for (const BodySplice& s : splices) n += s.base64 ? 0 : s.len;
  return n;
}

uint32_t uploadMs(const BodySplices& splices) {
  namespace orch = nimbus::orch;
  size_t n = 0;
  for (const BodySplice& s : splices) n += s.base64 ? spliceLen(s) : 0;
  if (!n || orch::budgetLink() != orch::BudgetLink::Device) return 0;
  return orch::roundOverheadMs(orch::BudgetLink::Device, n, true, 0, 0) - orch::kBudgetConnectMs;
}

void hintBeforeTexts(std::string& brief, const Directive& d, const char* hint) {
  if (d.files) brief.insert(std::min(d.files->textsAt, brief.size()), hint);
}

uint32_t answerRoom(const Directive& d, const std::string& model, uint32_t ms) {
  return d.files ? outputCapFor("anthropic", model, RoundKind::SingleShot, ms).maxTokens : 1024;
}

std::string cutBy(const Directive& d, const char* reason) {
  for (const char* whole : {"", "stop", "end_turn", "stop_sequence", "tool_calls", "tool_use"})
    if (!strcmp(reason, whole)) return std::string();
  return d.files ? wire::oneLine(reason).substr(0, 60) : std::string();
}

void putAnswer(ResultEnvelope& env, const std::string& kept, uint8_t cut) {
  const size_t text = kept.size() - cut;
  const std::string stopped = join({"the agent stopped before it finished (", kept.substr(text), ")"});   // as openai.cpp says it
  env.state = text || !cut ? JobState::Done : JobState::Error;
  if (env.state == JobState::Error) snprintf(env.error, sizeof(env.error), "%s", stopped.c_str());
  wire::ReplyWriter w(env.reply, sizeof(env.reply));
  w.append(kept.data(), text);   // cut UTF-8-safe with the visible 16 KB marker
  if (text && cut) w.appendTail(join({"\n[", stopped, ": this is its partial answer]"}));
}

}  // namespace helperparts
}  // namespace providers
}  // namespace agent
#endif

#include "helper_parts.h"

#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
#include <algorithm>
#include <vector>

#include "image_parts.h"   // kOpenAIDetail - the head's
#include "nimbus/harness/log.h"
#include "nimbus/harness/plain/helper_files.h"
#include "nimbus/harness/plain/texts.h"
#include "wire.h"

namespace agent {
namespace providers {
namespace helperparts {

namespace {

namespace tr = plain::texts::tool_results;
using plain::HelperFile;

constexpr char kPdfMime[] = "application/pdf";

void putText(ArduinoJson::JsonArray parts, const std::string& text, Wire w) {
  ArduinoJson::JsonObject t = parts.add<ArduinoJson::JsonObject>();
  t["type"] = w == Wire::Responses ? "input_text" : "text";
  wire::putFieldStr(t["text"], text, "the sub-agent task");
}

std::string dataUrl(const char* mime, const std::string& mark) { return std::string("data:") + mime + ";base64," + mark; }

void putAnthropic(ArduinoJson::JsonObject p, const HelperFile& f, const std::string& mark) {
  const bool image = f.kind == HelperFile::Kind::Image;
  p["type"] = image ? "image" : "document";
  p["source"]["type"] = "base64";
  p["source"]["media_type"] = image ? f.mime : kPdfMime;
  p["source"]["data"] = mark;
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
  putText(parts, tr::kBriefFile + f.name + tr::kBriefPartEnd, w);
  ArduinoJson::JsonObject p = parts.add<ArduinoJson::JsonObject>();
  if (w == Wire::Anthropic) putAnthropic(p, f, mark);
  else if (f.kind == HelperFile::Kind::Image) putPhoto(p, f, mark, w);
  else putPdf(p, f, mark, w);
}

struct Hit {
  size_t at, len;
  const HelperFile* f;
};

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
  std::vector<Hit> hits;
  for (size_t i = 0; i < d.files->files.size(); ++i) {
    const std::string mark = d.files->mark(i);
    const HelperFile& f = d.files->files[i];
    const size_t at = body.find(mark);
    if (at == std::string::npos || !f.bytes) {
      hlog::logf("wire: file %u of a sub-agent is missing from its request", (unsigned)i);
      return false;
    }
    hits.push_back({at, mark.size(), &f});
  }
  std::sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) { return a.at < b.at; });
  std::string cut;
  cut.reserve(body.size());
  size_t from = 0;
  for (const Hit& h : hits) {
    cut.append(body, from, h.at - from);
    out.push_back(BodySplice{cut.size(), h.f->bytes.get(), h.f->len, h.f->media()});
    from = h.at + h.len;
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

}  // namespace helperparts
}  // namespace providers
}  // namespace agent
#endif

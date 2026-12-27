// What a start hands to a helper (plain/helper_files.h), lane E2-SUB1.
#include "nimbus/harness/plain/helper_files.h"

#include <algorithm>
#include <cstring>

#include "nimbus/harness/jobs.h"                // the fence around words from outside
#include "nimbus/harness/plain/photo_sight.h"   // seesPhotos - the one answer to "does this model take photos"
#include "nimbus/harness/plain/rails.h"         // outsideFolder
#include "nimbus/harness/plain/texts.h"
#include "nimbus/orch/file_aids.h"     // join
#include "nimbus/orch/media_label.h"   // validRef
#include "nimbus/orch/path_rules.h"    // storePathFor - the path rule of the file tools
#include "nimbus/orch/psram_alloc.h"   // workingAlloc - a file's bytes sit in the large memory
#include "nimbus/orch/router_route.h"  // whose model a Cumulo selector names
#include "nimbus/orch/turn_images.h"   // sniffImageMime, animatedGif
#include "nimbus/orch/tx/search.h"     // findPhoto
#include "nimbus/orch/wire_limits.h"   // kJsonStrGuard
#include "nimbus/utf8.h"

namespace agent {
namespace plain {

static_assert(kHelperBriefMax < nimbus::orch::kJsonStrGuard, "the typed part of a brief is one string of the request");

namespace {

namespace tr = texts::tool_results;
using Kind = HelperFile::Kind;
using nimbus::orch::aids::detail::join;

constexpr size_t kHeadBytes = 512;           // enough to tell a picture, a PDF and a text apart
constexpr size_t kReadSlice = 32 * 1024;     // one hold of the card, as a photo of a turn

std::string bytesText(size_t n) { return std::to_string(n) + tr::kHelperBytes; }

const char* kindName(const HelperFile& f) {
  switch (f.kind) {
    case Kind::Text: return tr::kHelperText;
    case Kind::Image: return f.mime;
    case Kind::Pdf: return tr::kHelperPdf;
    default: return *f.mime ? tr::kHelperMoving : tr::kHelperOther;
  }
}

std::string described(const HelperFile& f) { return join({f.name, " (", kindName(f), ", ", bytesText(f.size), ")"}); }

std::shared_ptr<uint8_t> room(size_t n) {
  return std::shared_ptr<uint8_t>(static_cast<uint8_t*>(nimbus::orch::workingAlloc(n)), nimbus::orch::workingFree);
}

void also(std::string& all, const std::string& why, const char* between = "; ") {
  if (why.empty()) return;
  if (!all.empty()) all += between;
  all += why;
}

// The whole file, slice by slice; its reason when it cannot be had.
const char* readWhole(const HelperFileIo& io, HelperFile& f) {
  f.bytes = room(f.size);
  if (!f.bytes) return tr::kHelperNoMemory;
  for (size_t at = 0; at < f.size; at += kReadSlice)
    if (!io.read(f, at, f.bytes.get() + at, std::min(kReadSlice, f.size - at))) return tr::kHelperUnread;
  f.len = f.size;
  return nullptr;
}

// UTF-8 text: no zero byte, no sequence that is not one. `cut`: the bytes are only the file's beginning (its last
// character may be cut).
bool isText(const uint8_t* b, size_t n, bool cut) {
  if (std::memchr(b, 0, n)) return false;
  const size_t bad = nimbus::utf8InvalidAt(reinterpret_cast<const char*>(b), n);
  return bad == n || (cut && n - bad < 4);
}

// What the beginning of a file says of its kind ("Text" is only likely until the whole is read).
void sniff(HelperFile& f, const uint8_t* b, size_t n) {
  const char* mime = nimbus::orch::sniffImageMime(b, n);
  if (*mime) f.kind = Kind::Image, f.mime = mime;
  else if (n >= 5 && !std::memcmp(b, "%PDF-", 5)) f.kind = Kind::Pdf;
  else f.kind = isText(b, n, n < f.size) ? Kind::Text : Kind::Other;
}

// The whole file said it is not what its beginning said: a text with other bytes further on, a GIF that moves (a provider
// reads one frame of it).
bool wholeDiffers(const HelperFile& f) {
  if (f.kind == Kind::Text) return !isText(f.bytes.get(), f.len, false);
  return f.kind == Kind::Image && !std::strcmp(f.mime, "image/gif") && nimbus::orch::animatedGif(f.bytes.get(), f.len);
}

// A text as a JSON string holds it, into `to` (null: only counted). The two escapes of every string, and \u00XX below 0x20.
size_t jsonText(const uint8_t* b, size_t n, uint8_t* to) {
  static constexpr char kHex[] = "0123456789abcdef";
  size_t out = 0;
  const auto put = [&](char c) {
    if (to) to[out] = uint8_t(c);
    ++out;
  };
  for (size_t i = 0; i < n; ++i) {
    const uint8_t c = b[i];
    if (c == '"' || c == '\\' || c == '\n') put('\\'), put(c == '\n' ? 'n' : char(c));
    else if (c >= 0x20) put(char(c));
    else for (char e : {'\\', 'u', '0', '0', kHex[c >> 4], kHex[c & 0x0F]}) put(e);
  }
  return out;
}

const char* asJson(HelperFile& f) {
  if (f.outside) defangFenceClose(reinterpret_cast<char*>(f.bytes.get()), f.len);
  const size_t n = jsonText(f.bytes.get(), f.len, nullptr);
  std::shared_ptr<uint8_t> to = room(n);
  if (!to) return tr::kHelperNoMemory;
  f.len = jsonText(f.bytes.get(), f.len, to.get());
  f.bytes = std::move(to);
  return nullptr;
}

// A photo as the chat shows it: "p<ref>", "<ref>" or "[image 1/1 ref=<ref>]". Its name "p<ref>", or "" when it is no ref.
std::string photoNamed(const std::string& name) {
  const size_t eq = name.find("ref=");
  std::string ref = eq == std::string::npos ? name : name.substr(eq + 4, name.find_first_of("], ", eq) - eq - 4);
  if (!nimbus::orch::validRef(ref) && !ref.empty() && ref[0] == 'p') ref.erase(0, 1);
  return nimbus::orch::validRef(ref) ? "p" + ref : std::string();
}

bool findFile(const HelperFileIo& io, const std::string& chatId, HelperFile& f) {
  HelperFile found = f;
  const std::string photo = photoNamed(f.name);
  bool there = false;
  if (!photo.empty()) {
    found.name = photo;
    there = io.photo && io.photo(chatId, found);
  } else {
    const nimbus::orch::StorePath sp = nimbus::orch::storePathFor(f.name);
    if (sp.ok()) found.name = sp.str();
    there = sp.ok() && io.find(chatId, found);
    found.outside = found.outside || outsideFolder(found.name);
  }
  if (there) f = std::move(found);
  else f.unlooked = found.unlooked;
  return there;
}

size_t roomOf(Kind k) { return k == Kind::Text ? kHelperTextsMax : kHelperMediaMax; }

// One file, found and read as far as its kind needs; the reason when it cannot go, null when it can so far.
const char* lookUp(const HelperFileIo& io, const std::string& chatId, bool load, HelperFile& f) {
  if (!findFile(io, chatId, f)) return f.unlooked ? f.unlooked : tr::kHelperNoFile;
  if (!f.size) return tr::kHelperEmpty;
  uint8_t head[kHeadBytes];
  const size_t n = std::min(f.size, sizeof head);
  if (!io.read(f, 0, head, n)) return tr::kHelperUnread;
  sniff(f, head, n);
  if (f.kind == Kind::Other) return tr::kHelperKind;
  if (f.size > roomOf(f.kind)) return nullptr;   // its size is the reason (tooMuch), whatever its end holds
  const bool media = f.media() && std::strcmp(f.mime, "image/gif");
  if (media && !load) return nullptr;
  if (const char* why = readWhole(io, f)) return why;
  if (wholeDiffers(f)) return f.kind = Kind::Other, tr::kHelperKind;
  if (load) return f.kind == Kind::Text ? asJson(f) : nullptr;
  f.bytes.reset(), f.len = 0;
  return nullptr;
}

// The files of one sort go whole or not at all: "" when they fit together. Else the one that is too large by itself, or all.
std::string tooMuch(const HelperStart& s, bool media) {
  const size_t most = media ? kHelperMediaMax : kHelperTextsMax;
  size_t sum = 0;
  std::string names, large;
  for (const HelperFile& f : s.files) {
    if (f.media() != media) continue;
    sum += f.size;
    also(names, described(f), ", ");
    if (f.size > most) also(large, described(f), ", ");
  }
  if (sum <= most) return std::string();
  return join({large.empty() ? names : large, tr::kHelperRoom, bytesText(most), media ? tr::kHelperMediaTogether : tr::kHelperTogether});
}

std::string typedTooLong(const HelperStart& s, size_t task) {
  if (task > kHelperTaskMax) return join({tr::kHelperTask, bytesText(task), tr::kHelperTaskRoom, bytesText(kHelperTaskMax)});
  const size_t all = task + s.skill.size() + s.chat.size();
  const size_t most = kHelperBriefMax - 2000;   // the date line, the reply's limit and eight files' names
  return all <= most ? std::string() : join({tr::kHelperTyped, bytesText(all), tr::kHelperTypedRoom, bytesText(most)});
}

}  // namespace

bool HelperStart::media() const {
  return std::any_of(files.begin(), files.end(), [](const HelperFile& f) { return f.media(); });
}

void checkStart(const HelperFileIo& io, const HelperAsk& ask, bool load, HelperStart& s) {
  s.files.clear();
  also(s.cannot, typedTooLong(s, ask.task.size()));
  for (const std::string& name : ask.files) {
    HelperFile f;
    f.name = name;
    if (const char* why = lookUp(io, ask.chatId, load, f)) also(s.cannot, (why == tr::kHelperKind ? described(f) : f.name) + why);
    else s.files.push_back(std::move(f));
  }
  for (const bool media : {false, true}) also(s.cannot, tooMuch(s, media));
}

bool photoInChat(nimbus::orch::tx::TxFiles& files, const std::string& key, HelperFile& f, std::function<uint32_t()> nowMs) {
  namespace tx = nimbus::orch::tx;
  const std::unique_ptr<tx::Item> owner(new tx::Item());   // not on the turn's stack
  tx::PhotoScan scan;
  scan.nowMs = std::move(nowMs);
  scan.cardMs = 5000;   // newest first: a photo the assistant names is a late one
  bool found = false;
  if (!tx::findPhoto(files, key, f.name, *owner, found, scan).ok()) f.unlooked = tr::kHelperSearchCut;
  return found && !f.unlooked;
}

std::string namedCannot(const HelperNamed& n, const std::string& name) {
  using Is = HelperNamed::Is;
  const bool skill = n.is == Is::SkillWaits || n.is == Is::SkillOwnTurns;
  const char* why = nullptr;
  switch (n.is) {
    case Is::Skill:
    case Is::Connector: return std::string();
    case Is::Nothing: return tr::kNamedNothing + name;
    case Is::SkillWaits:
    case Is::Waits: why = tr::kNamedWaits; break;
    case Is::SkillOwnTurns: why = tr::kNamedOwnTurns; break;
    case Is::Off: why = tr::kNamedOff; break;
    case Is::Here: why = tr::kNamedHere; break;
    case Is::NoSignIn: why = tr::kNamedNoSignIn; break;
    case Is::CallOnly: why = tr::kNamedCall; break;
  }
  return join({skill ? tr::kNamedSkill : tr::kNamedConnector, name, why});
}

// One model by two names: the router's "openai/gpt-5.6-luna" is asked for as "gpt-5.6-luna" too.
static bool sameModel(const std::string& provider, const std::string& asked, const std::string& runs) {
  return asked == runs || (provider == "cumulo" && runs.size() > asked.size() && runs[runs.size() - asked.size() - 1] == '/' &&
                           !runs.compare(runs.size() - asked.size(), asked.size(), asked));
}

std::string runnerText(const char* lead, const std::string& runsOn, const std::string& askedProvider, const std::string& askedModel) {
  if (runsOn.empty()) return std::string();
  const size_t slash = runsOn.find('/');
  const std::string provider = runsOn.substr(0, slash), model = runsOn.substr(slash + 1);
  const bool asAsked = (askedProvider.empty() || askedProvider == provider) &&
                       (askedModel.empty() || sameModel(provider, askedModel, model));
  if (asAsked) return lead + runsOn;
  const char* const between = askedProvider.empty() || askedModel.empty() ? "" : "/";
  return join({lead, runsOn, tr::kAgentAsked, askedProvider, between, askedModel, ")"});
}

std::string gotText(const HelperStart& s) {
  std::string out = tr::kHelperGotTask;
  for (const HelperFile& f : s.files) out += ", " + described(f);
  if (!s.skill.empty()) out += tr::kHelperGotSkill + s.skillId;
  if (s.named.is == HelperNamed::Is::Connector) out += tr::kHelperGotConnector + s.skillId;
  if (!s.chat.empty()) out += tr::kHelperGotChat;
  return out;
}

std::string briefOf(HelperStart& s, const std::string& task, const std::string& now, const std::string& end) {
  std::string out = now;
  if (!s.skill.empty()) out += join({tr::kBriefSkill, s.skillId, tr::kBriefNameEnd, s.skill, tr::kBriefSkillEnd});
  out += task;
  if (!s.chat.empty()) out += "\n\n" + s.chat;
  out += end;
  std::string names;
  for (const HelperFile& f : s.files) names += f.name;
  const auto held = [&](const std::string& in) { return in.find("nfile:" + std::to_string(s.nonce) + ":") != std::string::npos; };
  for (s.nonce = 0; held(out) || held(names); ++s.nonce) {}   // the task, the chat or a name may hold one
  s.textsAt = out.size();
  for (size_t i = 0; i < s.files.size(); ++i) {
    const HelperFile& f = s.files[i];
    if (f.kind != Kind::Text) continue;
    out += join({"\n\n", tr::kBriefFile, f.name, tr::kBriefNameEnd});
    out += f.outside ? fenceOutsideContent(s.mark(i)) : s.mark(i);
  }
  return out;
}

// ---- which provider's helper takes a photo or a PDF ------------------------------------------------------------------------

namespace {

// PDFs, one row for each backend; a model behind Cumulo has its own provider's row, because the router passes a file that lies in
// the request on as it is. Photos have no list here: the model's sight decides (seesPhotos).
struct PdfRow {
  const char* provider;
  bool takes;          // the bytes go inside the request
  bool besidePhotos;   // with photos in the same request
};
constexpr PdfRow kPdfRows[] = {
    {"anthropic", true, true},   // user.message, document block, base64 source
    {"openai", true, true},      // Responses, input_file with file_data; over Cumulo chat completions, "file" with file_data
    {"zai", true, false},        // "file" part with file_data; "Not support passing both the file and image_url" (its documents)
    {"mistral", false, false},   // OPEN: a data URL is documented for chat completions, not for conversations; true once a real call took one
    {"custom", false, false},    // an own endpoint: nobody can know
};
const PdfRow* pdfRow(const std::string& provider, const std::string& model) {
  const std::string at = provider == "cumulo" ? nimbus::orch::resolveRouterRoute(model).upstream : provider;
  for (const PdfRow& r : kPdfRows)
    if (at == r.provider) return &r;
  return nullptr;
}

NotTaken photoNotTaken(const std::string& provider, const std::string& model, const HelperFile& f, size_t rank) {
  if (!seesPhotos(provider, model)) return NotTaken::Blind;
  const std::string mime = f.mime;
  return seesPhotos(provider, model, &mime, rank) ? NotTaken::None : NotTaken::Form;
}

NotTaken pdfNotTaken(const std::string& provider, const std::string& model, bool photos) {
  const PdfRow* r = pdfRow(provider, model);
  if (!r || !r->takes || !seesPhotos(provider, model)) return NotTaken::NoPdf;   // a PDF's pages are read as pictures too
  return photos && !r->besidePhotos ? NotTaken::Beside : NotTaken::None;
}

const char* whyText(NotTaken w) {
  switch (w) {
    case NotTaken::Blind: return tr::kHelperBlind;
    case NotTaken::Form: return tr::kHelperForm;
    case NotTaken::NoPdf: return tr::kHelperNoPdf;
    default: return tr::kHelperBeside;
  }
}

}  // namespace

// Is `provider` in the list `at`?
static bool among(const std::string& at, const std::string& provider) {
  return ("," + at + ",").find("," + provider + ",") != std::string::npos;
}

Refused notTakenBy(const std::string& provider, const std::string& model, const HelperStart& s) {
  const std::vector<HelperFile>& files = s.files;
  Refused out;
  size_t rank = 0;
  const bool photos = std::any_of(files.begin(), files.end(), [](const HelperFile& f) { return f.kind == Kind::Image; });
  for (const NotTaken w : {NotTaken::Blind, NotTaken::Form, NotTaken::NoPdf, NotTaken::Beside}) {
    std::string names;
    rank = 0;
    for (const HelperFile& f : files) {
      if (!f.media()) continue;
      const NotTaken is = f.kind == Kind::Image ? photoNotTaken(provider, model, f, rank++) : pdfNotTaken(provider, model, photos);
      if (is == w) also(names, described(f), ", ");
    }
    if (names.empty()) continue;
    out.why |= uint8_t(w);
    also(out.text, join({names, tr::kHelperCannotGo, provider, "/", model, whyText(w)}));
  }
  if (s.named.is == HelperNamed::Is::Connector && !among(s.named.at, provider)) {
    const bool token = s.named.token && provider == "anthropic";
    out.why |= uint8_t(token ? NotTaken::Token : NotTaken::NotThere);
    also(out.text, join({tr::kNamedConnector, s.skillId, tr::kHelperCannotGo, provider, token ? tr::kHelperToken : tr::kHelperNotThere}));
  }
  return out;
}

std::string takenByNone(const HelperStart& s, uint8_t why) {
  constexpr uint8_t kConnects = uint8_t(NotTaken::Token) | uint8_t(NotTaken::NotThere);
  std::string names;
  for (const HelperFile& f : s.files)
    if (f.media()) also(names, described(f), ", ");
  if (s.named.is == HelperNamed::Is::Connector) also(names, tr::kNamedConnector + s.skillId, ", ");
  if (!why) return names + tr::kHelperKind;
  if (!(why & ~kConnects)) return names + tr::kHelperNoneConnects;
  return names + (why == uint8_t(NotTaken::Blind) ? tr::kHelperNoneSees : why == uint8_t(NotTaken::NoPdf) ? tr::kHelperNonePdf : tr::kHelperNoneTakes);
}

}  // namespace plain
}  // namespace agent

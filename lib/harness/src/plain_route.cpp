// The route of a head and the pre-flight of every request (plain/route.h), lane E2-R4a.
#include "nimbus/harness/plain/route.h"

#include <cstring>

#include "nimbus/harness/output_caps.h"
#include "nimbus/harness/plain/photo_caps.h"   // photoHomeOfHead
#include "nimbus/harness/plain/photo_sight.h"
#include "nimbus/harness/plain/exchange.h"   // headSlugOf
#include "nimbus/harness/plain/prefix.h"     // the cache lifetimes
#include "nimbus/harness/providers.h"         // photoHomeOf
#include "nimbus/orch/router_route.h"
#include "nimbus/orch/turn_images.h"   // the provider's list, the name rule

namespace agent {
namespace plain {

namespace {

namespace caps = nimbus::orch::caps;

// A required cap the tables leave at 0 (a model no table row names): what the request carries.
constexpr uint32_t kRequiredCapFloor = 4096;

const char* pathTail(Dialect d) {
  switch (d) {
    case Dialect::AnthropicMessages: return "/messages";
    case Dialect::OpenAIResponses: return "/responses";
    case Dialect::ChatCompletions:
    case Dialect::Flat: return "/chat/completions";
  }
  return "/chat/completions";
}

// The router's upstream for a selector that names none: the one the dialect speaks for.
const char* defaultUpstream(Dialect d) { return d == Dialect::AnthropicMessages ? "anthropic" : "openai"; }

// The table slot of a provider slug; a custom endpoint is Messages or Chat by its dialect.
bool slotOf(const std::string& provider, Dialect d, caps::Slot& out) {
  if (!caps::slotFromHost(provider.c_str(), &out)) return false;
  if (out == caps::Slot::CustomChat && d == Dialect::AnthropicMessages) out = caps::Slot::CustomMessages;
  return true;
}

// The effort:: bit of an effort value (0: a value no row lists).
uint8_t effortBit(const std::string& e) {
  static const char* const kNames[] = {"none", "minimal", "low", "medium", "high", "xhigh", "max"};
  for (uint8_t i = 0; i < sizeof(kNames) / sizeof(kNames[0]); ++i)
    if (e == kNames[i]) return (uint8_t)(1u << i);
  return 0;
}

// The table facts a route reads beside its rows: the path's base, auth and version header.
void tableFacts(const HeadEndpoint& head, const std::string& routerBase, Route& r) {
  const caps::CapsTable& t = caps::builtinCaps();
  const caps::ProviderRow* p = r.caps.provider;
  std::string base = head.basePath;
  if (base.empty()) base = r.routed ? routerBase : p ? caps::poolStr(t, p->basePath) : "";
  if (base.empty()) base = "/v1";
  r.path = base + pathTail(r.dialect);
  const bool messages = r.dialect == Dialect::AnthropicMessages;
  r.auth = r.routed ? caps::Auth::Bearer : p ? p->auth : messages ? caps::Auth::XApiKey : caps::Auth::Bearer;
  r.version = p ? caps::poolStr(t, p->versionHeader) : "";
  if (!*r.version && messages) r.version = "2023-06-01";   // the Messages API requires one
}

// The cap mode of a route: its row's; with no row, the Messages API requires the field.
caps::CapMode capModeOf(const Route& route) {
  if (route.caps.provider) return route.caps.row.capMode;
  return route.dialect == Dialect::AnthropicMessages ? caps::CapMode::Required : caps::CapMode::SendAlways;
}

// A required cap the shared function left at 0 (a custom Messages model): Anthropic's table cap.
uint32_t requiredCap(const Route& route, const RenderInput& in) {
  const providers::RoundKind kind = in.toolChoiceNone ? providers::RoundKind::FinalRound : providers::RoundKind::ToolRound;
  const uint32_t table = providers::tableCap("anthropic", route.model, kind).maxTokens;
  return table ? table : kRequiredCapFloor;
}

// The output cap by the row's cap mode, then the caller's ceiling.
uint16_t capRule(const Route& route, uint32_t capCeiling, RenderInput& in) {
  const caps::CapMode mode = capModeOf(route);
  if (mode == caps::CapMode::Omit || (mode == caps::CapMode::OmitDirectCeilRouted && !route.routed)) {
    in.maxTokens = 0;
    return 0;
  }
  if (mode == caps::CapMode::OmitDirectCeilRouted) {   // routed: the billing ceiling (a router clamp lowers it)
    in.maxTokens = in.maxTokens && in.maxTokens < kRoutedCeilingTokens ? in.maxTokens : kRoutedCeilingTokens;
  } else if (in.maxTokens == 0 && mode == caps::CapMode::Required) {
    in.maxTokens = requiredCap(route, in);
  }
  if (!capCeiling || !in.maxTokens || in.maxTokens <= capCeiling) return 0;
  in.maxTokens = capCeiling;
  return dropped::kCapClamped;
}

// Photos: none as pixels on a row without image input; no provider file id where the route takes none.
uint16_t photoRule(const caps::ModelRow& row, PreflightState& own, RenderInput& in) {
  if (!in.photo) return 0;
  if (!(row.inputKinds & caps::input::kImage)) {
    const bool was = own.turn.photosBlind;
    own.turn.photosBlind = true;
    return was ? 0 : dropped::kPhotos;
  }
  if ((row.flags & caps::flag::kFileRef) || in.routedIds) return 0;
  in.inlineOnly = true;   // E2-PHO1: the planner holds the earlier photos to the inline budget
  own.photo = in.photo;
  in.photo = [&own](const std::string& ref, PhotoBytes& px) {
    const Status st = own.photo(ref, px);
    if (st.ok() && !px.fileId.empty()) {
      px.fileId.clear();
      own.lateDropped |= dropped::kFileRef;
    }
    return st;
  };
  return 0;
}

// ---- does a model take photos (plain/photo_sight.h, lane E2-FBK1) ------------------------------------------------------
// The provider a request reaches and the model it is asked for: a router selector's own two.
nimbus::orch::RouterRoute reached(const std::string& provider, const std::string& model) {
  if (provider == "cumulo") return nimbus::orch::resolveRouterRoute(model);
  nimbus::orch::RouterRoute r;
  r.upstream = provider;
  r.model = model;
  return r;
}

// A row of the model's own in the compiled table (never the one a slot keeps for models it does not know): 1 it takes
// images, 0 it does not, -1 no such row.
int tableImageInput(const nimbus::orch::RouterRoute& r) {
  caps::Slot slot;
  if (!caps::slotFromHost(r.upstream.c_str(), &slot)) return -1;
  const caps::Caps c = caps::capsFor(slot, r.model.c_str(), false);
  return !c.known ? -1 : (c.row.inputKinds & caps::input::kImage) ? 1 : 0;
}

}  // namespace

bool seesPhotos(const std::string& provider, const std::string& model, const std::string* mime, size_t rank) {
  const nimbus::orch::RouterRoute r = reached(provider, model);
  int listed = nimbus::orch::listedImageInput(r.upstream, r.model);
  if (listed < 0 && provider == "cumulo") listed = nimbus::orch::listedImageInput(provider, r.upstream + "/" + r.model);
  if (listed < 0) listed = tableImageInput(r);
  if (listed < 0) listed = nimbus::orch::headTakesImages(r.upstream, r.model);   // no list spoke: the name rule
  caps::Slot slot;
  if (listed != 1 || !mime || !caps::slotFromHost(r.upstream.c_str(), &slot)) return listed == 1;
  const caps::ModelRow& row = caps::capsFor(slot, r.model.c_str(), provider == "cumulo").row;
  return (!row.imagesMax || rank < row.imagesMax) && takesFormat(row.imageFormats, *mime);
}

bool takesFormat(uint8_t formats, const std::string& mime) {
  const uint8_t fmt = mime == "image/jpeg" ? caps::imgfmt::kJpeg : mime == "image/png" ? caps::imgfmt::kPng
                      : mime == "image/gif"  ? caps::imgfmt::kGif  : mime == "image/webp" ? caps::imgfmt::kWebp : 0;
  return !formats || !fmt || (formats & fmt);
}

void resolveRow(const HeadEndpoint& head, const TurnCtx& turn, Route& out, const caps::RefusedFields* refused) {
  if (!out.hasSlot) return;
  out.caps = caps::capsFor(out.slot, out.model.c_str(), out.routed, refused);
  if (out.slot == caps::Slot::CustomChat && head.toolsVerified) out.caps.row.flags |= caps::flag::kTools;
  if (refused) out.refused = refused->fieldsFor(out.slot, out.model.c_str(), out.routed);
  // Photos by the answer the message was built on (lane E2-FBK1), never by the table alone.
  const bool sees = out.routed ? seesPhotos("cumulo", out.provider + "/" + out.model) : seesPhotos(out.provider, out.model);
  if (!sees) out.caps.row = caps::narrowed(out.caps.row, caps::refused::kImage);
  else if (!(out.refused & caps::refused::kImage)) out.caps.row.inputKinds |= caps::input::kImage;
}

Status resolveRoute(const HeadEndpoint& head, const TurnCtx& turn, Route& out, const caps::RefusedFields* refused) {
  out = Route{};
  out.head = &head;
  out.dialect = turn.dialect;
  out.model = turn.model;
  out.routed = head.routed;
  const std::string slug = headSlugOf(turn, head);
  if (slug.empty()) {   // nothing names the head: the wire's own facts, no row
    tableFacts(head, "", out);
    return Status::fail(Err::InvalidArgument, "plain::resolveRoute.head");
  }
  out.routed = out.routed || slug == "cumulo";
  out.key = nimbus::orch::tx::HeadKey{slug, turn.model, head.routed};
  out.provider = slug;
  std::string routerBase;
  if (slug == "cumulo") {   // a routed head is its upstream's, under the router's path
    const nimbus::orch::RouterRoute rr = nimbus::orch::resolveRouterRoute(turn.model, defaultUpstream(turn.dialect));
    out.provider = rr.upstream;
    out.model = rr.model;
    routerBase = rr.basePath;
  }
  out.capHost = out.provider == "custom" && out.dialect == Dialect::AnthropicMessages ? "anthropic" : out.provider;
  out.hasSlot = slotOf(out.provider, out.dialect, out.slot);
  resolveRow(head, turn, out, refused);
  tableFacts(head, routerBase, out);
  out.realBytesMax = out.routed ? kRoutedRealBytesMax : 0;
  nimbus::orch::tx::HeadBudget b;
  if (nimbus::orch::tx::budgetFor(out.key, nimbus::orch::tx::kDefaultProfile, b).ok()) out.bodyCap = b.bodyCap;
  return Status::success();
}

int photoHomeOfHead(const std::string& slug, const std::string& model, bool routed, Dialect d) {
  if (routed) return d == Dialect::AnthropicMessages ? 2 : d == Dialect::OpenAIResponses ? 3 : -1;
  caps::Slot slot;   // E2-FBK1: a row that names no file ids (photoRule sends its photos as bytes) wants no copies
  const bool ids = caps::slotFromHost(slug.c_str(), &slot) && (caps::capsFor(slot, model.c_str(), false).row.flags & caps::flag::kFileRef);
  return ids ? providers::photoHomeOf(slug) : -1;
}

uint32_t cacheLifeS(const HeadEndpoint& head, const TurnCtx& turn, bool longMarks) {
  Route r;
  if (resolveRoute(head, turn, r).ok() && r.caps.row.cacheStyle == caps::CacheStyle::OpenaiBreakpoints) return kCacheOpenAiS;
  return longMarks ? kCacheLongS : kCacheShortS;
}

uint16_t preflight(const Route& route, uint32_t capCeiling, PreflightState& own, RenderInput& in) {
  own.turn = *in.turn;
  own.head = *in.head;
  own.lateDropped = 0;
  in.turn = &own.turn;
  in.head = &own.head;
  in.route = &route;
  in.lateDropped = &own.lateDropped;
  uint16_t d = capRule(route, capCeiling, in);
  if (!route.caps.provider) return d;   // a host no table slot names: the wire's defaults, as before
  const caps::ModelRow& row = route.caps.row;
  if (!own.head.effort.empty() && !(row.effortSet & effortBit(own.head.effort))) {
    own.head.effort.clear();
    d |= dropped::kEffort;
  }
  if (in.answerSchema && *in.answerSchema && row.structured == caps::Structured::None) {
    in.answerSchema = nullptr;
    d |= dropped::kSchema;
  }
  // Tool choice none is a guard's last round: left out only where the table knows the model takes
  // none, or the model refused it this boot (an unknown model's 400 brings it here once).
  const bool noneKnown = route.caps.known || (route.refused & caps::refused::kChoiceNone);
  if (in.toolChoiceNone && noneKnown && !(row.toolChoice & caps::choice::kNone)) {
    in.toolChoiceNone = false;
    d |= dropped::kChoiceNone;
  }
  return d | photoRule(row, own, in);
}

}  // namespace plain
}  // namespace agent

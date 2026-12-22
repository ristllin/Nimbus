#include "nimbus/tg_updates.h"

#include <ArduinoJson.h>

#include <cstdio>

#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
#include "nimbus/utf8.h"   // utf8Window: the forwarded name's cut
#endif

namespace nimbus {
namespace tg {

using ArduinoJson::DeserializationError;
using ArduinoJson::DeserializationOption::Filter;
using ArduinoJson::DeserializationOption::NestingLimit;
using ArduinoJson::JsonArrayConst;
using ArduinoJson::JsonDocument;
using ArduinoJson::JsonObject;
using ArduinoJson::JsonObjectConst;
using ArduinoJson::JsonVariantConst;

namespace {

// Telegram ids are int64 (chat ids go negative for groups/channels). Render
// exactly, never via a lossy float.
std::string idToStr(JsonVariantConst v) {
  if (v.is<long long>()) {
    char b[24];
    snprintf(b, sizeof(b), "%lld", v.as<long long>());
    return std::string(b);
  }
  if (v.is<const char*>()) return std::string(v.as<const char*>());
  return std::string();
}

#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
// Who wrote a forwarded message first, by the fields of either Bot API: the first that is there.
std::string forwardedNameOf(JsonObjectConst msg) {
  const JsonObjectConst o = msg["forward_origin"];
  const char* name = "";
  for (const JsonVariantConst v : {o["sender_user"]["first_name"], o["sender_user_name"], o["sender_chat"]["title"],
                                   o["chat"]["title"], msg["forward_from"]["first_name"], msg["forward_sender_name"],
                                   msg["forward_from_chat"]["title"]})
    if (!name[0]) name = v | "";
  std::string out = utf8Window(name, 0, 0, kForwardedNameMax);
  for (char& c : out)
    if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F) c = ' ';
  return out;
}

void keepForwardedNames(JsonObject m) {
  const JsonObject o = m["forward_origin"].to<JsonObject>();
  o["type"] = true;
  o["sender_user"]["first_name"] = true;
  o["sender_user_name"] = true;
  o["sender_chat"]["title"] = true;
  o["chat"]["title"] = true;
  m["forward_from"]["first_name"] = true;
  m["forward_from_chat"]["title"] = true;
}
#endif

}  // namespace

bool parseUpdates(const char* body, size_t len, std::vector<Update>& out,
                  bool& okFlag, bool& truncatedTail) {
  out.clear();
  okFlag = false;
  truncatedTail = false;
  if (!body || len == 0) return false;

  // Filter: keep only the fields we act on. Filtered parse allocates for the KEPT
  // subset only, so a big body stays cheap. One array-element filter (result[0])
  // applies to every result entry.
  JsonDocument filter;
  filter["ok"] = true;
  JsonObject r = filter["result"][0].to<JsonObject>();
  r["update_id"] = true;
  JsonObject ed = r["edited_message"].to<JsonObject>();
  ed["message_id"] = true;
  ed["date"] = true;
  ed["edit_date"] = true;
  ed["chat"]["id"] = true;
  JsonObject m = r["message"].to<JsonObject>();
  m["message_id"] = true;
  m["date"] = true;
  m["media_group_id"] = true;
  m["text"] = true;
  m["caption"] = true;
  m["chat"]["id"] = true;
  m["from"]["first_name"] = true;
  m["from"]["username"] = true;
  m["voice"]["file_id"] = true;
  m["voice"]["file_unique_id"] = true;
  m["voice"]["file_size"] = true;
  JsonObject md = m["document"].to<JsonObject>();
  md["file_id"] = true;
  md["file_unique_id"] = true;
  md["file_name"] = true;
  md["mime_type"] = true;
  md["file_size"] = true;
  JsonObject mp = m["photo"][0].to<JsonObject>();
  mp["file_id"] = true;
  mp["file_unique_id"] = true;
  mp["file_size"] = true;
  mp["width"] = true;
  mp["height"] = true;
  m["video"]["file_id"] = true;
  m["video"]["file_size"] = true;
  m["sticker"]["file_id"] = true;
  // Forward markers: presence only (Bot API 7 forward_origin, and the older fields).
  m["forward_origin"]["type"] = true;
  m["forward_from"]["id"] = true;
  m["forward_from_chat"]["id"] = true;
  m["forward_sender_name"] = true;
  m["forward_date"] = true;
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
  keepForwardedNames(m);
#endif
  m["audio"]["file_id"] = true;
  m["audio"]["file_size"] = true;
  m["video_note"]["file_id"] = true;
  m["video_note"]["file_size"] = true;
  m["animation"]["file_id"] = true;
  m["animation"]["file_size"] = true;

  JsonDocument doc;
  DeserializationError err =
      deserializeJson(doc, body, len, Filter(filter), NestingLimit(12));
  if (err) {
    // A body cut mid-JSON (oversized batch) - signal the caller to re-poll narrow.
    if (err == DeserializationError::IncompleteInput) truncatedTail = true;
    return false;
  }
  okFlag = doc["ok"] | false;
  if (!okFlag) return true;   // parsed fine, but Telegram reported not-ok

  for (JsonObjectConst u : doc["result"].as<JsonArrayConst>()) {
    Update up;
    up.updateId = u["update_id"] | 0;
    if (up.updateId <= 0) continue;
    JsonObjectConst msg = u["message"];
    // Non-message updates (edited_message, channel_post, callback_query, ...) have
    // no "message"; keep the update (so the caller can still advance the offset)
    // but with empty content. An edit keeps its ids and edit time only.
    JsonObjectConst edit = u["edited_message"];
    if (msg.isNull() && !edit.isNull()) {
      up.edited = true;
      up.chatId = idToStr(edit["chat"]["id"]);
      up.messageId = edit["message_id"] | 0ll;
      up.date = edit["edit_date"] | (edit["date"] | 0ll);
    }
    if (!msg.isNull()) {
      up.messageId = msg["message_id"] | 0ll;
      up.date = msg["date"] | 0ll;
      up.mediaGroupId = idToStr(msg["media_group_id"]);
      up.chatId = idToStr(msg["chat"]["id"]);
      const char* fn = msg["from"]["first_name"] | "";
      const char* un = msg["from"]["username"] | "";
      up.from = fn[0] ? std::string(fn) : std::string(un);
      up.forwarded = !msg["forward_origin"].isNull() || !msg["forward_from"].isNull() ||
                     !msg["forward_from_chat"].isNull() || !msg["forward_sender_name"].isNull() ||
                     !msg["forward_date"].isNull();
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
      if (up.forwarded) up.forwardedFrom = forwardedNameOf(msg);
#endif
      if (msg["text"].is<const char*>()) {
        up.text = msg["text"].as<const char*>();
      } else if (msg["caption"].is<const char*>()) {
        up.text = msg["caption"].as<const char*>();
        up.textIsCaption = true;
      }
      // At most one attachment; documents/photos are the files-lane handoff.
      Attachment& a = up.attachment;
      if (msg["voice"]["file_id"].is<const char*>()) {
        a.kind = Attachment::Kind::Voice;
        a.fileId = msg["voice"]["file_id"].as<const char*>();
        a.fileUniqueId = msg["voice"]["file_unique_id"] | "";
        a.fileSize = msg["voice"]["file_size"] | 0u;
      } else if (msg["document"]["file_id"].is<const char*>()) {
        a.kind = Attachment::Kind::Document;
        a.fileId = msg["document"]["file_id"].as<const char*>();
        a.fileUniqueId = msg["document"]["file_unique_id"] | "";
        a.fileName = msg["document"]["file_name"] | "";
        a.mime = msg["document"]["mime_type"] | "";
        a.fileSize = msg["document"]["file_size"] | 0u;
      } else if (!msg["photo"].isNull()) {
        // Telegram offers the same photo at several resolutions. Pick the LARGEST
        // legible one that fits kPhotoPickBudget, not the largest outright: the device
        // downloads it over one TLS socket, base64s it into PSRAM, writes it into every
        // request that reads it and pays for it in vision tokens, and on a fragmented
        // heap a 1280 px copy's request body is too large to send reliably (see
        // kPhotoPickBudget). When no legible rendition fits, take the SMALLEST legible
        // one within kPhotoBudget (something legible beats a thumbnail), then the
        // largest within kPhotoBudget, then the smallest.
        // file_size is OPTIONAL in the Bot API. When it is missing everywhere,
        // there is nothing to compare, so take the LAST entry: Telegram lists
        // renditions ascending, and the last is the full-size one the old
        // largest-wins code chose. (Falling back to "smallest" here pinned every
        // sizeless photo to the ~90px thumbnail - legible to nobody.)
        JsonVariantConst best, smallest, last, bestAny, smallestLegible;
        uint32_t bestSz = 0, smallestSz = 0, bestAnySz = 0, smallestLegibleSz = 0;
        bool anySize = false;
        for (JsonVariantConst ph : msg["photo"].as<JsonArrayConst>()) {
          const uint32_t sz = ph["file_size"] | 0u;
          last = ph;
          if (!sz) continue;
          anySize = true;
          if (smallest.isNull() || sz < smallestSz) { smallest = ph; smallestSz = sz; }
          if (sz > kPhotoBudget) continue;   // over the download cap: only the smallest fallback
          if (sz >= bestAnySz) { bestAny = ph; bestAnySz = sz; }
          if (!photoLegible(ph["width"] | 0u, ph["height"] | 0u)) continue;
          if (smallestLegible.isNull() || sz < smallestLegibleSz) { smallestLegible = ph; smallestLegibleSz = sz; }
          if (sz <= kPhotoPickBudget && sz >= bestSz) { best = ph; bestSz = sz; }
        }
        if (best.isNull() && !smallestLegible.isNull()) { best = smallestLegible; bestSz = smallestLegibleSz; }
        if (best.isNull() && !bestAny.isNull()) { best = bestAny; bestSz = bestAnySz; }
        if (best.isNull() && anySize) { best = smallest; bestSz = smallestSz; }
        if (best.isNull()) { best = last; bestSz = 0; }
        if (!best.isNull() && best["file_id"].is<const char*>()) {
          a.kind = Attachment::Kind::Photo;
          a.fileId = best["file_id"].as<const char*>();
          a.fileUniqueId = best["file_unique_id"] | "";
          a.fileSize = bestSz;
          a.width = best["width"] | 0u;
          a.height = best["height"] | 0u;
        }
      } else if (msg["video"]["file_id"].is<const char*>()) {
        a.kind = Attachment::Kind::Video;
        a.fileId = msg["video"]["file_id"].as<const char*>();
        a.fileSize = msg["video"]["file_size"] | 0u;
      } else if (msg["sticker"]["file_id"].is<const char*>()) {
        a.kind = Attachment::Kind::Sticker;
        a.fileId = msg["sticker"]["file_id"].as<const char*>();
      } else {
        // Kinds the turn path does not take (it reads only their caption), kept so
        // the archive's class test sees every kind the parser can name.
        static const struct { const char* key; Attachment::Kind kind; } kMore[] = {
            {"audio", Attachment::Kind::Audio},
            {"video_note", Attachment::Kind::VideoNote},
            {"animation", Attachment::Kind::Animation},
        };
        for (const auto& km : kMore) {
          if (!msg[km.key]["file_id"].is<const char*>()) continue;
          a.kind = km.kind;
          a.fileId = msg[km.key]["file_id"].as<const char*>();
          a.fileSize = msg[km.key]["file_size"] | 0u;
          break;
        }
      }
    }
    out.push_back(std::move(up));
  }
  return true;
}

}  // namespace tg
}  // namespace nimbus

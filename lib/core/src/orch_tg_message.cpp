#include "tg_message.h"

#ifdef NIMBUS_TG_EVERY_KIND

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <utility>
#include <vector>

#include "nimbus/orch/command.h"   // isCommandText: a command stays byte for byte
#include "nimbus/orch/tg_kinds.h"  // every word a model reads of it (its JSON keys stand here)
#include "nimbus/utf8.h"

// tg_message - see the header (lane E2-IN1).
namespace nimbus::tg::msgjson {

using ArduinoJson::JsonArray;
using ArduinoJson::JsonArrayConst;
using ArduinoJson::JsonObject;
using ArduinoJson::JsonObjectConst;
using ArduinoJson::JsonVariantConst;

namespace {

using Kind = Attachment::Kind;

// What a message holds besides words, in detection order: an animation also carries a document, and a venue a location.
struct KindKey {
  const char* key;
  Kind kind;
};
constexpr KindKey kKindKeys[] = {
    {"animation", Kind::Animation}, {"photo", Kind::Photo},       {"video", Kind::Video},     {"video_note", Kind::VideoNote},
    {"voice", Kind::Voice},         {"audio", Kind::Audio},       {"sticker", Kind::Sticker}, {"document", Kind::Document},
    {"venue", Kind::Venue},         {"location", Kind::Location}, {"contact", Kind::Contact}, {"poll", Kind::Poll},
};

// Telegram's service messages (Bot API 9): what a chat tells its members about itself. Nobody sent them to the assistant,
// so they stay silent. The filter needs the shape of each value: v a plain one, o an object, a an array.
struct ServiceKey {
  const char* key;
  char shape;
};
constexpr ServiceKey kServiceKeys[] = {
    {"new_chat_members", 'a'}, {"new_chat_photo", 'a'},
    {"new_chat_title", 'v'}, {"delete_chat_photo", 'v'}, {"group_chat_created", 'v'}, {"supergroup_chat_created", 'v'},
    {"channel_chat_created", 'v'}, {"migrate_to_chat_id", 'v'}, {"migrate_from_chat_id", 'v'}, {"connected_website", 'v'},
    {"left_chat_member", 'o'}, {"pinned_message", 'o'}, {"message_auto_delete_timer_changed", 'o'},
    {"forum_topic_created", 'o'}, {"forum_topic_edited", 'o'}, {"forum_topic_closed", 'o'}, {"forum_topic_reopened", 'o'},
    {"general_forum_topic_hidden", 'o'}, {"general_forum_topic_unhidden", 'o'},
    {"video_chat_scheduled", 'o'}, {"video_chat_started", 'o'}, {"video_chat_ended", 'o'},
    {"video_chat_participants_invited", 'o'}, {"write_access_allowed", 'o'}, {"users_shared", 'o'}, {"user_shared", 'o'},
    {"chat_shared", 'o'}, {"successful_payment", 'o'}, {"refunded_payment", 'o'}, {"passport_data", 'o'},
    {"proximity_alert_triggered", 'o'}, {"boost_added", 'o'}, {"chat_background_set", 'o'}, {"web_app_data", 'o'},
    {"checklist_tasks_done", 'o'}, {"checklist_tasks_added", 'o'}, {"direct_message_price_changed", 'o'},
    {"paid_message_price_changed", 'o'}, {"giveaway_created", 'o'}, {"giveaway_completed", 'o'}, {"gift", 'o'},
    {"unique_gift", 'o'}, {"gift_upgrade_sent", 'o'}, {"suggested_post_approved", 'o'},
    {"suggested_post_approval_failed", 'o'}, {"suggested_post_declined", 'o'}, {"suggested_post_paid", 'o'},
    {"suggested_post_refunded", 'o'}, {"chat_owner_left", 'o'}, {"chat_owner_changed", 'o'},
};

// The addresses added to one message stay bounded (the turn's batch has a ceiling, msg_batch.h); one too long is left out
// whole, never cut: half an address leads elsewhere.
constexpr size_t kLinkMax = 1024, kLinksMax = 4096;

// One line: a line break or another control character is a space.
std::string oneLine(std::string s) {
  for (char& c : s)
    if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F) c = ' ';
  return s;
}

std::string shownName(const char* name) { return oneLine(utf8Window(name, 0, 0, kForwardedNameMax)); }

// The first of `names` that is there.
std::string firstName(std::initializer_list<JsonVariantConst> names) {
  for (const JsonVariantConst v : names) {
    const char* n = v | "";
    if (n[0]) return shownName(n);
  }
  return std::string();
}

// Who wrote a message first, by its forward_origin or an external_reply's origin.
std::string originName(JsonObjectConst o) {
  return firstName({o["sender_user"]["first_name"], o["sender_user_name"], o["sender_chat"]["title"], o["chat"]["title"]});
}

// ---- the filter ----------------------------------------------------------------

void keepFields(JsonObject o, std::initializer_list<const char*> keys) {
  for (const char* k : keys) o[k] = true;
}

// Everything `wordsOf` reads: a message's own words or a message's it replies to.
void keepWords(JsonObject m) {
  keepFields(m, {"text", "caption"});
  for (const char* list : {"entities", "caption_entities"})
    keepFields(m[list][0].to<JsonObject>(), {"type", "offset", "length", "url"});
  keepFields(m["location"].to<JsonObject>(), {"latitude", "longitude", "live_period"});
  const JsonObject venue = m["venue"].to<JsonObject>();
  keepFields(venue, {"title", "address"});
  keepFields(venue["location"].to<JsonObject>(), {"latitude", "longitude"});
  keepFields(m["contact"].to<JsonObject>(), {"phone_number", "first_name", "last_name"});
  const JsonObject poll = m["poll"].to<JsonObject>();
  poll["question"] = true;
  keepFields(poll["options"][0].to<JsonObject>(), {"text", "voter_count"});
}

void keepOrigin(JsonObject o) {
  keepFields(o, {"type", "date", "sender_user_name"});
  o["sender_user"]["first_name"] = true;
  o["sender_chat"]["title"] = true;
  o["chat"]["title"] = true;
}

// Which of kKindKeys is there; the words' fields (keepWords) are kept beside it.
void keepKinds(JsonObject m) {
  for (const KindKey& k : kKindKeys) {
    if (k.kind == Kind::Photo) (void)m[k.key].to<JsonArray>();
    else if (m[k.key].isNull()) m[k.key]["file_id"] = true;
  }
}

// Who wrote a forwarded message, in either Bot API's fields.
void keepForward(JsonObject m) {
  keepFields(m, {"forward_sender_name", "forward_date"});
  m["forward_from"]["first_name"] = true;
  m["forward_from_chat"]["title"] = true;
  keepOrigin(m["forward_origin"].to<JsonObject>());
}

void keepReply(JsonObject m) {
  const JsonObject to = m["reply_to_message"].to<JsonObject>();
  keepWords(to);
  keepKinds(to);
  keepForward(to);
  keepFields(to, {"message_id", "date"});
  keepFields(to["from"].to<JsonObject>(), {"id", "is_bot", "first_name", "username"});
  to["sender_chat"]["title"] = true;
  (void)to["forum_topic_created"].to<JsonObject>();
  const JsonObject other = m["external_reply"].to<JsonObject>();
  keepOrigin(other["origin"].to<JsonObject>());
  keepKinds(other);
  keepFields(m["quote"].to<JsonObject>(), {"text", "is_manual"});
}

// ---- the words -----------------------------------------------------------------

// The byte at which UTF-16 unit `units` of `s` begins (Telegram counts entities in UTF-16 units).
size_t byteAt(const std::string& s, long units) {
  size_t i = 0;
  while (i < s.size() && units > 0) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    units -= c >= 0xF0 ? 2 : 1;
    ++i;
    while (i < s.size() && (static_cast<unsigned char>(s[i]) & 0xC0) == 0x80) ++i;
  }
  return i;
}

// The words show the address already ("example.com" linked to https://example.com/).
bool showsAddress(const std::string& words, std::string url) {
  for (const char* scheme : {"https://", "http://"})
    if (url.rfind(scheme, 0) == 0) url.erase(0, std::strlen(scheme));
  if (!url.empty() && url.back() == '/') url.pop_back();
  return words.find(url) != std::string::npos;
}

// Takes addresses until the message's bound; counts what it leaves out.
class Links {
 public:
  bool take(const std::string& url) {
    if (url.size() > kLinkMax || used_ + url.size() > kLinksMax) return ++left_, false;
    used_ += url.size();
    return true;
  }
  std::string rest() const { return linksLeftOut(left_); }

 private:
  size_t used_ = 0;
  int left_ = 0;
};

// The text with the address of every linked word after it: "the menu (https://...)".
std::string withLinks(const char* text, JsonArrayConst entities) {
  const std::string s(text);
  std::vector<std::pair<size_t, std::string>> at;   // the byte a link's words end at, its address
  Links links;
  for (const JsonObjectConst e : entities) {
    if (std::strcmp(e["type"] | "", "text_link") != 0) continue;
    const std::string url = oneLine(e["url"] | "");
    const long from = e["offset"] | 0l;
    const size_t begin = byteAt(s, from), end = byteAt(s, from + (e["length"] | 0l));
    if (url.empty() || end < begin || showsAddress(s.substr(begin, end - begin), url)) continue;
    if (links.take(url)) at.emplace_back(end, url);
  }
  std::stable_sort(at.begin(), at.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  std::string out;
  size_t done = 0;
  for (const auto& [end, url] : at) {
    out.append(s, done, end - done);
    out += " (" + url + ")";
    done = end;
  }
  out.append(s, done, std::string::npos);
  const std::string rest = links.rest();
  return rest.empty() ? out : out + "\n" + rest;
}

// (Arduino.h has a macro named degrees.)
std::string shortDegrees(JsonVariantConst v) {
  char b[24];
  std::snprintf(b, sizeof b, "%.5f", v | 0.0);
  std::string s(b);
  while (s.back() == '0') s.pop_back();
  if (s.back() == '.') s.pop_back();
  return s;
}
std::string pointOf(JsonObjectConst l) { return shortDegrees(l["latitude"]) + ", " + shortDegrees(l["longitude"]); }

std::string contactOf(JsonObjectConst c) {
  std::string out = c["first_name"] | "";
  const char *last = c["last_name"] | "", *phone = c["phone_number"] | "";
  if (last[0]) out += std::string(" ") + last;
  if (phone[0]) out += std::string(", ") + phone;
  return out;
}

std::string venueOf(JsonObjectConst v) {
  const char* address = v["address"] | "";
  return std::string(v["title"] | "") + (address[0] ? ", " : "") + address + " (" + pointOf(v["location"]) + ")";
}

std::string pollOf(JsonObjectConst p) {
  std::vector<PollAnswer> answers;
  for (const JsonObjectConst o : p["options"].as<JsonArrayConst>()) answers.push_back({o["text"] | "", o["voter_count"] | 0l});
  return pollWords(p["question"] | "", answers);
}

// A message that is a place, a contact or a poll, in words ("" for any other kind).
std::string shareOf(JsonObjectConst m, Kind kind) {
  switch (kind) {
    case Kind::Location: return shareLine(kind, pointOf(m["location"]), !m["location"]["live_period"].isNull());
    case Kind::Venue: return shareLine(kind, venueOf(m["venue"]));
    case Kind::Contact: return shareLine(kind, contactOf(m["contact"]));
    case Kind::Poll: return shareLine(kind, pollOf(m["poll"]));
    default: return std::string();
  }
}

Kind kindOf(JsonObjectConst m) {
  for (const KindKey& k : kKindKeys)
    if (!m[k.key].isNull()) return k.kind;
  return Kind::None;
}

// A message's words with their addresses: its text, its caption, or what it shares.
std::string wordsOf(JsonObjectConst m, Kind kind) {
  if (m["text"].is<const char*>()) return withLinks(m["text"], m["entities"]);
  if (m["caption"].is<const char*>()) return withLinks(m["caption"], m["caption_entities"]);
  return shareOf(m, kind);
}

bool isService(JsonObjectConst m) {
  return std::any_of(std::begin(kServiceKeys), std::end(kServiceKeys),
                     [&m](const ServiceKey& k) { return !m[k.key].isNull(); });
}

std::string buttonsOf(JsonObjectConst m) {
  std::vector<Link> buttons;
  Links links;
  for (const JsonArrayConst row : m["reply_markup"]["inline_keyboard"].as<JsonArrayConst>())
    for (const JsonObjectConst b : row) {
      const std::string url = oneLine(b["url"] | "");
      if (!url.empty() && links.take(url)) buttons.push_back({shownName(b["text"] | ""), url});
    }
  const std::string shown = buttonsLine(buttons), rest = links.rest();
  return shown + (shown.empty() || rest.empty() ? "" : " ") + rest;
}

// ---- the reply -----------------------------------------------------------------

bool isForward(JsonObjectConst m) {
  return !m["forward_origin"].isNull() || !m["forward_from"].isNull() || !m["forward_from_chat"].isNull() ||
         !m["forward_sender_name"].isNull() || !m["forward_date"].isNull();
}

// Whose words the message `to` holds. Its bot is this one in a private chat (no other can be there) or by its id. A
// forwarded message's words are never those of the one who forwarded it.
void fillWhose(JsonObjectConst message, JsonObjectConst to, int64_t botId, Reply& r) {
  const JsonObjectConst from = to["from"];
  const int64_t id = from["id"] | int64_t(0);
  const bool bot = from["is_bot"] | false;
  if (isForward(to)) {
    r.name = forwardName(to);
  } else if (!to["sender_chat"].isNull()) {
    r.name = firstName({to["sender_chat"]["title"]});
  } else if (bot && ((botId && id == botId) || !std::strcmp(message["chat"]["type"] | "", "private"))) {
    r.whose = Reply::Whose::Assistant;
  } else if (!bot && id && id == (message["from"]["id"] | int64_t(0))) {
    r.whose = Reply::Whose::Sender;
  } else {
    r.name = firstName({from["first_name"], from["username"]});
  }
}

std::shared_ptr<const Reply> replyOf(JsonObjectConst m, int64_t botId) {
  const JsonObjectConst to = m["reply_to_message"], other = m["external_reply"], quote = m["quote"];
  if (to.isNull() && other.isNull()) return nullptr;
  if (!to["forum_topic_created"].isNull()) return nullptr;   // every message of a forum's topic "replies" to its start
  auto r = std::make_shared<Reply>();
  std::string words;
  if (!to.isNull()) {
    fillWhose(m, to, botId, *r);
    r->kind = kindOf(to);
    r->date = to["date"] | int64_t(0);
    r->messageId = to["message_id"] | int64_t(0);
    words = wordsOf(to, r->kind);
  } else {   // a message of another chat, or another topic
    r->name = originName(other["origin"]);
    r->kind = kindOf(other);
    r->date = other["origin"]["date"] | int64_t(0);
  }
  const char* picked = quote["text"] | "";
  r->quoted = picked[0] && ((quote["is_manual"] | false) || words.empty());
  if (r->quoted) words = picked;
  r->cut = words.size() > kReplyTextMax;
  r->text = oneLine(utf8Window(words, 0, 0, kReplyTextMax));
  return r;
}

// ---- the file ------------------------------------------------------------------

// Telegram's stable id of a file nobody here reads (the duplicate guard's key); and an animation is one although the same
// message names it a document too.
void fillFile(JsonObjectConst m, Attachment& a) {
  if (m["animation"]["file_id"].is<const char*>()) {
    a = Attachment();
    a.kind = Kind::Animation;
    a.fileId = m["animation"]["file_id"].as<const char*>();
    a.fileSize = m["animation"]["file_size"] | 0u;
  }
  if (!a.fileUniqueId.empty()) return;
  for (const KindKey& k : kKindKeys)
    if (k.kind == a.kind && k.kind != Kind::Photo) a.fileUniqueId = m[k.key]["file_unique_id"] | "";
}

}  // namespace

std::string forwardName(JsonObjectConst m) {
  const std::string origin = originName(m["forward_origin"]);
  return !origin.empty() ? origin
                         : firstName({m["forward_from"]["first_name"], m["forward_sender_name"], m["forward_from_chat"]["title"]});
}

void keep(JsonObject m) {
  keepWords(m);
  keepForward(m);
  for (const char* k : {"video", "sticker", "audio", "video_note", "animation"}) m[k]["file_unique_id"] = true;
  for (const ServiceKey& k : kServiceKeys) {
    if (k.shape == 'v') m[k.key] = true;
    else if (k.shape == 'a') (void)m[k.key].to<JsonArray>();
    else (void)m[k.key].to<JsonObject>();
  }
  m["chat"]["type"] = true;
  m["from"]["id"] = true;
  keepFields(m["reply_markup"]["inline_keyboard"][0][0].to<JsonObject>(), {"text", "url"});
  keepReply(m);
}

void fill(JsonObjectConst m, int64_t botId, Update& up) {
  Attachment& a = up.attachment;
  fillFile(m, a);
  const bool command = a.kind == Kind::None && !up.forwarded && orch::isCommandText(up.text);
  if (a.kind == Kind::None && (up.text.empty() || up.textIsCaption)) {   // a caption stands under something
    const Kind k = kindOf(m);
    if (!shareOf(m, k).empty()) a.kind = k;
    else if (!isService(m)) a.kind = Kind::Other;
  }
  if (!command) up.text = wordsOf(m, a.kind);
  up.reply = replyOf(m, botId);
  up.buttons = buttonsOf(m);
}

}  // namespace nimbus::tg::msgjson
#endif

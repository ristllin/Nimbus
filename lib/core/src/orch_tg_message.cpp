#include "tg_message.h"

#ifdef NIMBUS_TG_EVERY_KIND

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
// so they stay silent. The filter needs the shape of each value: a plain one, an object, a list. (A list of keys is one
// text here, each key ended by \0: a table of pointers costs the image 8 B a key.)
constexpr char kServicePlain[] =
    "new_chat_title\0delete_chat_photo\0group_chat_created\0supergroup_chat_created\0channel_chat_created\0"
    "migrate_to_chat_id\0migrate_from_chat_id\0connected_website\0";
constexpr char kServiceObjects[] =
    "left_chat_member\0pinned_message\0message_auto_delete_timer_changed\0forum_topic_created\0"
    "forum_topic_edited\0forum_topic_closed\0forum_topic_reopened\0general_forum_topic_hidden\0"
    "general_forum_topic_unhidden\0video_chat_scheduled\0video_chat_started\0video_chat_ended\0"
    "video_chat_participants_invited\0write_access_allowed\0users_shared\0user_shared\0chat_shared\0"
    "successful_payment\0refunded_payment\0passport_data\0proximity_alert_triggered\0boost_added\0"
    "chat_background_set\0web_app_data\0checklist_tasks_done\0checklist_tasks_added\0"
    "direct_message_price_changed\0paid_message_price_changed\0giveaway_created\0giveaway_completed\0gift\0"
    "unique_gift\0gift_upgrade_sent\0suggested_post_approved\0suggested_post_approval_failed\0"
    "suggested_post_declined\0suggested_post_paid\0suggested_post_refunded\0chat_owner_left\0"
    "chat_owner_changed\0";
constexpr char kServiceLists[] =
    "new_chat_members\0new_chat_photo\0";

// `each(key)` for every key of such a list, until it answers true.
template <typename Each>
bool anyKey(const char* keys, const Each& each) {
  for (; *keys; keys += std::strlen(keys) + 1)
    if (each(keys)) return true;
  return false;
}

// One read a shape: a field by its key costs a call here, not a copy of the library's code.
JsonObjectConst part(JsonObjectConst o, const char* key) { return o[key]; }
JsonArrayConst list(JsonObjectConst o, const char* key) { return o[key]; }
const char* str(JsonObjectConst o, const char* key) { return o[key] | ""; }
int64_t num(JsonObjectConst o, const char* key) { return o[key] | int64_t(0); }
bool yes(JsonObjectConst o, const char* key) { return o[key] | false; }
bool has(JsonObjectConst o, const char* key) { return !o[key].isNull(); }
bool hasOne(JsonObjectConst o, const char* keys) {
  return anyKey(keys, [&o](const char* k) { return has(o, k); });
}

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
std::string firstName(std::initializer_list<const char*> names) {
  for (const char* n : names)
    if (n[0]) return shownName(n);
  return std::string();
}

// Who wrote a message first, by its forward_origin or an external_reply's origin.
std::string originName(JsonObjectConst o) {
  return firstName({str(part(o, "sender_user"), "first_name"), str(o, "sender_user_name"),
                    str(part(o, "sender_chat"), "title"), str(part(o, "chat"), "title")});
}

// ---- the filter ----------------------------------------------------------------

void keepFields(JsonObject o, const char* keys) {
  anyKey(keys, [&o](const char* k) { return o[k] = true, false; });
}

// The same for the fields of `o`'s object `key`, beside what is kept of it already.
JsonObject keepIn(JsonObject o, const char* key, const char* keys) {
  JsonObject in = o[key];
  if (in.isNull()) in = o[key].to<JsonObject>();
  keepFields(in, keys);
  return in;
}

// And for each object of its list `key`.
void keepEach(JsonObject o, const char* key, const char* keys) { keepFields(o[key][0].to<JsonObject>(), keys); }

// Everything `wordsOf` reads: a message's own words or a message's it replies to.
void keepWords(JsonObject m) {
  keepFields(m, "text\0caption\0");
  keepEach(m, "entities", "type\0offset\0length\0url\0");
  keepEach(m, "caption_entities", "type\0offset\0length\0url\0");
  keepIn(m, "location", "latitude\0longitude\0live_period\0");
  keepIn(keepIn(m, "venue", "title\0address\0"), "location", "latitude\0longitude\0");
  keepIn(m, "contact", "phone_number\0first_name\0last_name\0");
  keepEach(keepIn(m, "poll", "question\0"), "options", "text\0voter_count\0");
}

void keepOrigin(JsonObject from, const char* key) {
  const JsonObject o = keepIn(from, key, "type\0date\0sender_user_name\0");
  keepIn(o, "sender_user", "first_name\0");
  keepIn(o, "sender_chat", "title\0");
  keepIn(o, "chat", "title\0");
}

// Which of kKindKeys is there; the words' fields (keepWords) are kept beside it.
void keepKinds(JsonObject m) {
  for (const KindKey& k : kKindKeys) {
    if (k.kind == Kind::Photo) (void)m[k.key].to<JsonArray>();
    else if (!has(m, k.key)) keepIn(m, k.key, "file_id\0");
  }
}

// Who wrote a forwarded message, in either Bot API's fields.
void keepForward(JsonObject m) {
  keepFields(m, "forward_sender_name\0forward_date\0");
  keepIn(m, "forward_from", "first_name\0");
  keepIn(m, "forward_from_chat", "title\0");
  keepOrigin(m, "forward_origin");
}

void keepReply(JsonObject m) {
  const JsonObject to = keepIn(m, "reply_to_message", "message_id\0date\0");
  keepWords(to);
  keepKinds(to);
  keepForward(to);
  keepIn(to, "from", "id\0is_bot\0first_name\0username\0");
  keepIn(to, "sender_chat", "title\0");
  keepIn(to, "forum_topic_created", "");
  const JsonObject other = keepIn(m, "external_reply", "");
  keepOrigin(other, "origin");
  keepKinds(other);
  keepIn(m, "quote", "text\0is_manual\0");
}

// ---- the words -----------------------------------------------------------------

// The byte at which UTF-16 unit `units` of `s` begins (Telegram counts entities in UTF-16 units).
size_t byteAt(const std::string& s, int64_t units) {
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
    if (std::strcmp(str(e, "type"), "text_link") != 0) continue;
    const std::string url = oneLine(str(e, "url"));
    const int64_t from = num(e, "offset");
    const size_t begin = byteAt(s, from), end = byteAt(s, from + num(e, "length"));
    if (url.empty() || end < begin || showsAddress(s.substr(begin, end - begin), url) || !links.take(url)) continue;
    at.emplace_back(end, url);   // in order already as Telegram sends them; one that is not finds its place
    for (size_t i = at.size() - 1; i > 0 && at[i].first < at[i - 1].first; --i) std::swap(at[i], at[i - 1]);
  }
  std::string out;
  size_t done = 0;
  for (const auto& [end, url] : at) {
    out.append(s, done, end - done);
    out.append(" (").append(url).append(")");
    done = end;
  }
  out.append(s, done, std::string::npos);
  const std::string rest = links.rest();
  if (!rest.empty()) out.append("\n").append(rest);
  return out;
}

// (Arduino.h has a macro named degrees.)
void addDegrees(std::string& out, JsonObjectConst l, const char* key) {
  char b[24];
  std::snprintf(b, sizeof b, "%.5f", l[key] | 0.0);
  size_t n = std::strlen(b);   // not snprintf's answer: that is the length it wanted
  while (b[n - 1] == '0') --n;
  if (b[n - 1] == '.') --n;
  out.append(b, n);
}
std::string pointOf(JsonObjectConst l) {
  std::string out;
  addDegrees(out, l, "latitude");
  out += ", ";
  addDegrees(out, l, "longitude");
  return out;
}

// Adds `words` with what stands before them, when there are any.
void addPart(std::string& out, const char* before, const char* words) {
  if (words[0]) out.append(before).append(words);
}

std::string contactOf(JsonObjectConst c) {
  std::string out = str(c, "first_name");
  addPart(out, " ", str(c, "last_name"));
  addPart(out, ", ", str(c, "phone_number"));
  return out;
}

std::string venueOf(JsonObjectConst v) {
  std::string out = str(v, "title");
  addPart(out, ", ", str(v, "address"));
  return out.append(" (").append(pointOf(part(v, "location"))).append(")");
}

std::string pollOf(JsonObjectConst p) {
  std::vector<PollAnswer> answers;
  for (const JsonObjectConst o : list(p, "options")) answers.push_back({str(o, "text"), (long)num(o, "voter_count")});
  return pollWords(str(p, "question"), answers);
}

// A message that is a place, a contact or a poll, in words ("" for any other kind).
std::string shareOf(JsonObjectConst m, Kind kind) {
  std::string words;
  switch (kind) {
    case Kind::Location: words = pointOf(part(m, "location")); break;
    case Kind::Venue: words = venueOf(part(m, "venue")); break;
    case Kind::Contact: words = contactOf(part(m, "contact")); break;
    case Kind::Poll: words = pollOf(part(m, "poll")); break;
    default: return words;
  }
  return shareLine(kind, words, kind == Kind::Location && has(part(m, "location"), "live_period"));
}

Kind kindOf(JsonObjectConst m) {
  for (const KindKey& k : kKindKeys)
    if (has(m, k.key)) return k.kind;
  return Kind::None;
}

// A message's words with their addresses: its text, its caption, or what it shares.
std::string wordsOf(JsonObjectConst m, Kind kind) {
  if (m["text"].is<const char*>()) return withLinks(str(m, "text"), list(m, "entities"));
  if (m["caption"].is<const char*>()) return withLinks(str(m, "caption"), list(m, "caption_entities"));
  return shareOf(m, kind);
}

bool isService(JsonObjectConst m) {
  return hasOne(m, kServicePlain) || hasOne(m, kServiceObjects) || hasOne(m, kServiceLists);
}

std::string buttonsOf(JsonObjectConst m) {
  std::vector<Link> buttons;
  Links links;
  for (const JsonArrayConst row : list(part(m, "reply_markup"), "inline_keyboard"))
    for (const JsonObjectConst b : row) {
      const std::string url = oneLine(str(b, "url"));
      if (!url.empty() && links.take(url)) buttons.push_back({shownName(str(b, "text")), url});
    }
  std::string shown = buttonsLine(buttons);
  const std::string rest = links.rest();
  if (!shown.empty() && !rest.empty()) shown += ' ';
  return shown += rest;
}

// ---- the reply -----------------------------------------------------------------

bool isForward(JsonObjectConst m) {
  return hasOne(m, "forward_origin\0forward_from\0forward_from_chat\0forward_sender_name\0forward_date\0");
}

// Whose words the message `to` holds. Its bot is this one in a private chat (no other can be there) or by its id. A
// forwarded message's words are never those of the one who forwarded it.
void fillWhose(JsonObjectConst message, JsonObjectConst to, int64_t botId, Reply& r) {
  const JsonObjectConst from = part(to, "from");
  const int64_t id = num(from, "id");
  const bool bot = yes(from, "is_bot");
  if (isForward(to)) {
    r.name = forwardName(to);
  } else if (has(to, "sender_chat")) {
    r.name = firstName({str(part(to, "sender_chat"), "title")});
  } else if (bot && ((botId && id == botId) || !std::strcmp(str(part(message, "chat"), "type"), "private"))) {
    r.whose = Reply::Whose::Assistant;
  } else if (!bot && id && id == num(part(message, "from"), "id")) {
    r.whose = Reply::Whose::Sender;
  } else {
    r.name = firstName({str(from, "first_name"), str(from, "username")});
  }
}

std::shared_ptr<const Reply> replyOf(JsonObjectConst m, int64_t botId) {
  const JsonObjectConst to = part(m, "reply_to_message"), other = part(m, "external_reply"), quote = part(m, "quote");
  if (to.isNull() && other.isNull()) return nullptr;
  if (has(to, "forum_topic_created")) return nullptr;   // every message of a forum's topic "replies" to its start
  auto r = std::make_shared<Reply>();
  std::string words;
  if (!to.isNull()) {
    fillWhose(m, to, botId, *r);
    r->kind = kindOf(to);
    r->date = num(to, "date");
    r->messageId = num(to, "message_id");
    words = wordsOf(to, r->kind);
  } else {   // a message of another chat, or another topic
    r->name = originName(part(other, "origin"));
    r->kind = kindOf(other);
    r->date = num(part(other, "origin"), "date");
  }
  const char* picked = str(quote, "text");
  r->quoted = picked[0] && (yes(quote, "is_manual") || words.empty());
  if (r->quoted) words = picked;
  r->cut = words.size() > kReplyTextMax;
  r->text = oneLine(utf8Window(words, 0, 0, kReplyTextMax));
  return r;
}

// ---- the file ------------------------------------------------------------------

// Telegram's stable id of a file nobody here reads (the duplicate guard's key); and an animation is one although the same
// message names it a document too.
void fillFile(JsonObjectConst m, Attachment& a) {
  const JsonObjectConst moving = part(m, "animation");
  if (str(moving, "file_id")[0]) {
    a = Attachment();
    a.kind = Kind::Animation;
    a.fileId = str(moving, "file_id");
    a.fileSize = moving["file_size"] | 0u;
  }
  if (!a.fileUniqueId.empty()) return;
  for (const KindKey& k : kKindKeys)
    if (k.kind == a.kind && k.kind != Kind::Photo) a.fileUniqueId = str(part(m, k.key), "file_unique_id");
}

}  // namespace

std::string forwardName(JsonObjectConst m) {
  const std::string origin = originName(part(m, "forward_origin"));
  if (!origin.empty()) return origin;
  return firstName({str(part(m, "forward_from"), "first_name"), str(m, "forward_sender_name"),
                    str(part(m, "forward_from_chat"), "title")});
}

void keep(JsonObject m) {
  keepWords(m);
  keepForward(m);
  for (const char* k : {"video", "sticker", "audio", "video_note", "animation"}) keepIn(m, k, "file_unique_id\0");
  keepFields(m, kServicePlain);
  anyKey(kServiceObjects, [&m](const char* k) { return m[k].to<JsonObject>(), false; });
  anyKey(kServiceLists, [&m](const char* k) { return m[k].to<JsonArray>(), false; });
  keepIn(m, "chat", "type\0");
  keepIn(m, "from", "id\0");
  keepFields(keepIn(m, "reply_markup", "")["inline_keyboard"][0][0].to<JsonObject>(), "text\0url\0");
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

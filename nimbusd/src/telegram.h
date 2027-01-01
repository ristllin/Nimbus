#pragma once
#include <atomic>
#include <string>
#include <vector>

#include <ArduinoJson.h>

#include "daemon_config.h"
#include "nimbus/harness/http.h"
#include "nimbus/telegram_offset.h"
#include "nimbus/orch/media_label.h"   // kMediaTooLarge (lane E2-ALB1)
#include "nimbus/net/tg_buttons.h"   // a card's buttons, a tap's answer (lane E2-ASK2)
#include "nimbus/net/tg_message_body.h"   // kTgNoPreviewJson
#include "nimbus/net/tg_reply_drain.h"   // TgSend: what one upload proved
#include "nimbus/orch/deliver_text.h"   // lane RB-Q1c: the device's deliver function (sanitise, split, HTML)
#include "nimbus/orch/spend_guard.h"   // sentWithoutAnswer
#include "nimbus/tg_updates.h"
#include "posix_fs.h"

// telegram - the daemon's Telegram channel (the persona lives here, same as the
// physical device). Long-poll getUpdates + sendMessage over the injected
// HttpTransport, using the SAME portable parser (nimbus::tg::parseUpdates) and
// offset arithmetic (nimbus::core::nextTelegramOffset) the device runs, so the
// wire handling is byte-identical. The ESP32 task/TLS discipline drops out; the
// long-poll loop, the getMe validation and the send path stay. The chat-id auth
// gate is NOT here: every parsed update is returned, and the daemon routes each one
// through TelegramAccess (the device's fail-closed allowlist + RBAC, CUM-459), so
// an unlisted chat can be queued for approval and told so rather than dropped.
//
// The transport is injected, so the whole channel is host-tested against a fake
// Telegram server (no network) - see tests/test_telegram.cpp.
//
// Offset durability: the confirmed offset is persisted (atomic write) after each
// batch, so a restart never re-delivers an already-handled update (which would
// re-run the turn and double-answer). This is the channel's restart-safety. The
// file carries the bot id the offset belongs to ("<offset> <bot id>", the id half
// of the token - public, never the secret): update ids are per-bot, so an offset
// from another bot is reset to 0 instead of silently skipping the new bot's
// messages forever.
namespace nimbusd {

// Telegram's id of the last file this process sent (sendMedia), for the one result that names it: a voice note's.
inline std::atomic<int64_t>& lastMediaId() {
  static std::atomic<int64_t> id{0};
  return id;
}

class TelegramChannel {
 public:
  TelegramChannel(std::string token, agent::HttpTransport* http, std::string offsetPath)
      : token_(std::move(token)), http_(http), offsetPath_(std::move(offsetPath)) {
    std::string s;
    if (fsutil::readFile(offsetPath_, s)) {
      // "<offset> <bot id>[ <update> <tries>]": the offset is that bot's; then the
      // update a process ended over, and how often. A file from before the bot
      // fingerprint carried no bot id, and neither belongs to this token's bot
      // until proven same.
      long long storedBot = 0;
      int offset = 0, serving = 0, tries = 0;
      (void)std::sscanf(s.c_str(), "%d %lld %d %d", &offset, &storedBot, &serving, &tries);
      offset_ = offset;
      serving_ = serving;
      tries_ = tries;
      if (storedBot != bot()) {
        // A stale high offset on a different bot makes getUpdates answer ok with
        // an empty result forever, silently skipping every message (the device
        // resets its cursor on a live token swap for the same reason). Start at
        // 0: Telegram re-serves at most the one unconfirmed page.
        offset_ = serving_ = tries_ = 0;
      }
    }
  }
  int64_t bot() const { return nimbus::core::tgBotIdOf(token_.c_str()); }

  // Validate the bot token via getMe. On success fills `botUsername` and returns
  // true; on failure fills `err`. The provisioning-time check the plan requires.
  bool getMe(std::string& botUsername, std::string& err) {
    agent::HttpResponse resp;
    if (!call("getMe", "", resp, err)) return false;
    if (resp.status != 200) {
      err = "getMe HTTP " + std::to_string(resp.status);
      return false;
    }
    if (resp.body.find("\"ok\":true") == std::string::npos) {
      err = "getMe not ok";
      return false;
    }
    // Minimal, dependency-light extraction of result.username.
    botUsername = jsonStr(resp.body, "username");
    return true;
  }

  // One long-poll cycle: getUpdates from the current offset, parse, and return
  // every whole update in wire order (the caller gates them). The offset moves as the caller
  // is done with each (begin, taken), not here. `err` is set on a transport or
  // parse failure (returns false); an empty poll is a successful empty vector.
  bool poll(int timeoutS, std::vector<nimbus::tg::Update>& out, std::string& err) {
    out.clear();
    const std::string q = "offset=" + std::to_string(offset_) +
                          "&timeout=" + std::to_string(timeoutS) + "&limit=20" + kTgKinds;
    agent::HttpResponse resp;
    // Long-poll needs a client timeout longer than the server hold.
    if (!call("getUpdates?" + q, "", resp, err, (uint32_t)(timeoutS + 15) * 1000)) return false;
    if (resp.status != 200) { err = "getUpdates HTTP " + std::to_string(resp.status); return false; }

    std::vector<nimbus::tg::Update> ups;
    bool ok = false, truncated = false;
    if (!nimbus::tg::parseUpdates(resp.body.c_str(), resp.body.size(), ups, ok, truncated,
                                  nimbus::core::tgBotIdOf(token_.c_str()))) {
      err = "getUpdates parse failed";
      return false;
    }
    out = ups;
    return true;
  }

  // Lane E2-HST1: a batch is served one update at a time (an album: `first` to `last`, as one), and Telegram may forget
  // each when it is done: a kill in between loses none of them and repeats none.
  // `begin` before anything of it is fetched or said. False: it ended the process twice already, and is passed by.
  bool begin(int32_t first, int32_t last) {
    tries_ = first == serving_ ? tries_ + 1 : 1;
    serving_ = first;
    last_ = last;
    persistOffset();
    return tries_ <= kMaxTries;
  }
  // The update a message that is served now came with.
  int32_t serving() const { return last_; }
  // It is over, or a message that waits on the volume.
  void taken() {
    if (!serving_) return;
    offset_ = nimbus::core::nextTelegramOffset(offset_, last_);
    serving_ = tries_ = 0;
    persistOffset();
  }
  // At a start: `newest` waits on the volume. When the process before this one ended between the two steps, its offset
  // still stands before it.
  void waitsAlready(int32_t newest) {
    if (!serving_ || newest < serving_) return;
    last_ = newest;
    taken();
  }

  // Send a message to a chat, as the device sends it (lane RB-Q1c): the one deliver
  // function (nimbus/orch/deliver_text.h) makes the text safe to display, cuts it into
  // parts Telegram takes (a long reply is several messages, the text byte for byte) and
  // renders each part as parse_mode=HTML (CUM-995, lane MD51: tgHtml converts the markdown
  // subset and entity-escapes everything else, so a model reply can never inject markup).
  // If Telegram rejects a part's entities (a 400), that part is resent plain: formatting
  // may degrade, the text never does. A part that failed in any other way (no answer, no
  // connection, a 429, a 5xx) is sent once more, up to `copies`: read twice at most, and
  // never dropped by one break of the network. Returns false + the first reason when a part
  // did not go out (the parts after it are still tried, so one bad part never loses the rest).
  bool sendMessage(const std::string& chatId, const std::string& text, std::string& err,
                   int copies = nimbus::net::kTgUnconfirmedCopies) {
    bool all = true;
    for (const nimbus::orch::TelegramPart& p : nimbus::orch::deliverText(text)) {
      std::string e;
      if (sendPart(chatId, p, copies, e) == nimbus::net::TgSend::Ok) continue;
      all = false;
      if (err.empty()) err = e;
    }
    return all;
  }

  // A text of the `send` tool: how far it came. Unconfirmed: not all of it is known to be there, and a part of it is, or may be, so
  // it is never called unsent and never sent again by itself. Sent without an answer a part counts as out, as in sendReply.
  nimbus::net::TgSend sendWords(const std::string& chatId, const std::string& text, std::string& err) {
    using nimbus::net::TgSend;
    bool all = true, some = false;
    TgSend last = TgSend::NotSent;
    for (const nimbus::orch::TelegramPart& p : nimbus::orch::deliverText(text)) {
      std::string e;
      last = sendPart(chatId, p, nimbus::net::kTgUnconfirmedCopies, e);
      const bool there = last == TgSend::Ok || nimbus::orch::sentWithoutAnswer(0, e);
      all = all && there;
      some = some || there || last == TgSend::Unconfirmed;
      if (!there && err.empty()) err = e;
    }
    return all ? TgSend::Ok : some ? TgSend::Unconfirmed : last;
  }

  // A line of the instance's own that its caller sends again by itself when this says false: one try. Sent without an
  // answer it may be there, so it counts as out (lane E2-MOV1).
  bool sendNotice(const std::string& chatId, const std::string& text, std::string& err) {
    return sendMessage(chatId, text, err, 1) || nimbus::orch::sentWithoutAnswer(0, err);
  }

  // A reply: sent without an answer it counts as out, as a notice does (lane E2-SAY1), after the tries it has.
  bool sendReply(const std::string& chatId, const std::string& text, std::string& err) {
    return sendMessage(chatId, text, err) || nimbus::orch::sentWithoutAnswer(0, err);
  }

  // Lane E2-ASK2: a card that waits for the owner, or a text he asked to see: every character as it is, in as many messages as it
  // takes, the buttons under the last. Sent without an answer one counts as out. False: not all of it went out, and the rest did not
  // follow; with more than eight messages nothing did.
  bool sendAsk(const std::string& chatId, const std::string& text, const nimbus::net::TgButtons& buttons, std::string& err) {
    const std::vector<std::string> parts = nimbus::orch::splitDeliverable(text, nimbus::orch::kTelegramPartBytes);
    if (parts.size() > nimbus::orch::kTelegramMaxParts) return err = "the text is too long", false;
    for (size_t i = 0; i < parts.size(); ++i) {
      const std::string keys = i + 1 < parts.size() ? std::string() : nimbus::net::tgKeyboardJson(buttons);
      const std::string body = std::string("{\"chat_id\":") + jsonNum(chatId) + "," + nimbus::net::kTgNoPreviewJson + ",\"text\":" + jsonQuote(parts[i]) +
                               (keys.empty() ? std::string() : ",\"reply_markup\":" + keys) + "}";
      if (!simple("sendMessage", body, err) && !nimbus::orch::sentWithoutAnswer(0, err)) return false;
    }
    return true;
  }
  // The small line on the tapped button; a tap nobody answers keeps its wheel turning on his phone.
  void answerTap(const std::string& queryId, const std::string& toast) {
    const std::string q = nimbus::net::tgTapAnswer(queryId, toast);
    std::string err;
    if (!q.empty()) (void)simple("answerCallbackQuery?" + q, "", err);
  }
  // A message's new text; its buttons go with the old one. False: it stands as it was.
  bool editText(const std::string& chatId, int64_t messageId, const std::string& text, std::string& err) {
    return simple("editMessageText", "{\"chat_id\":" + jsonNum(chatId) + ",\"message_id\":" + std::to_string(messageId) + "," +
                                         nimbus::net::kTgNoPreviewJson + ",\"text\":" + jsonQuote(text) + "}", err);
  }
  void dropButtons(const std::string& chatId, int64_t messageId) {
    std::string err;
    (void)simple("editMessageReplyMarkup", "{\"chat_id\":" + jsonNum(chatId) + ",\"message_id\":" + std::to_string(messageId) + "}", err);
  }

  // The typing indicator (lane PROG): Telegram shows it ~5 s, so a long turn's
  // round boundaries re-send it and the chat never stops looking alive.
  bool sendChatAction(const std::string& chatId, const std::string& action, std::string& err, uint32_t timeoutMs = 30000) {
    return simple("sendChatAction", std::string("{\"chat_id\":") + jsonNum(chatId) + ",\"action\":" + jsonQuote(action) + "}", err, timeoutMs);
  }

  // Download one file by its Telegram id (getFile, then the file host). A file over
  // `maxBytes` is refused by its reported size, before any bytes move.
  bool fetchFile(const std::string& fileId, size_t maxBytes, std::string& out, std::string& err) {
    agent::HttpResponse resp;
    if (!call("getFile?file_id=" + fileId, "", resp, err)) return false;
    if (resp.status != 200) { err = "the download failed"; return false; }
    JsonDocument d;
    if (deserializeJson(d, resp.body)) { err = "the download failed"; return false; }
    const std::string path = d["result"]["file_path"] | "";
    if (path.empty()) { err = "the download failed"; return false; }
    if ((d["result"]["file_size"] | (uint64_t)0) > maxBytes) {
      err = nimbus::orch::kMediaTooLarge;
      return false;
    }
    agent::HttpRequest req;
    req.method = "GET";
    req.host = "api.telegram.org";
    req.path = "/file/bot" + token_ + "/" + path;
    req.timeoutMs = 30000;
    req.maxResponseBytes = maxBytes + 1;   // Telegram may omit file_size: stop reading past it
    agent::HttpResponse file;
    std::string e;
    if (!http_ || !http_->exec(req, file, e) || file.status != 200) { err = "the download failed"; return false; }
    if (file.body.size() > maxBytes) { err = nimbus::orch::kMediaTooLarge; return false; }   // Telegram may omit file_size
    out = file.body;
    return true;
  }

  // One file upload (lane E2-REP3, engine 2's send): `kind` "photo" (sendPhoto), "document" (sendDocument) or
  // "voice" (sendVoice, an MP3), a multipart body with the chat, the caption when there is one, and the bytes.
  // Unconfirmed: it went out whole and no answer came, so the chat may have it (`err` says what was seen).
  nimbus::net::TgSend sendMedia(const std::string& chatId, const std::string& kind, const std::string& name,
                 const std::string& bytes, const std::string& caption, std::string& err) {
    using nimbus::net::TgSend;
    if (!http_) { err = "no transport"; return TgSend::NotSent; }
    const char* method = kind == "photo" ? "/sendPhoto" : kind == "document" ? "/sendDocument" : kind == "voice" ? "/sendVoice" : "";
    if (!*method) { err = "unknown kind"; return TgSend::NotSent; }
    std::string boundary = "nimbusd-media-0";
    while (bytes.find(boundary) != std::string::npos || caption.find(boundary) != std::string::npos)
      boundary += "x";
    agent::HttpRequest req;
    req.method = "POST";
    req.host = "api.telegram.org";
    req.path = "/bot" + token_ + method;
    req.timeoutMs = 60000;
    req.headers.push_back({"Content-Type", "multipart/form-data; boundary=" + boundary});
    req.body = mediaBody(boundary, chatId, kind, name, caption) + bytes + "\r\n--" + boundary + "--\r\n";
    agent::HttpResponse resp;
    nimbus::net::TgSendSeen seen;
    seen.connected = seen.wroteAll = http_->exec(req, resp, err) || nimbus::orch::sentWithoutAnswer(resp.status, err);
    seen.status = resp.status;
    const TgSend sent = nimbus::net::classifyTgSend(seen);
    if (sent != TgSend::Ok) {
      if (err.empty()) err = kind + " upload HTTP " + std::to_string(resp.status);
      return sent;
    }
    JsonDocument d;
    (void)deserializeJson(d, resp.body);
    lastMediaId() = d["result"]["message_id"] | (int64_t)0;
    return sent;
  }

  int32_t offset() const { return offset_; }

 private:
  // The updates asked for: messages (as before this was said), and the taps on a card's buttons (lane E2-ASK2).
  static constexpr char kTgKinds[] = "&allowed_updates=%5B%22message%22%2C%22edited_message%22%2C%22callback_query%22%5D";
  // One call whose answer is only yes or no.
  bool simple(const std::string& method, const std::string& body, std::string& err, uint32_t timeoutMs = 30000) {
    agent::HttpResponse resp;
    if (!call(method, body, resp, err, timeoutMs)) return false;
    if (resp.status == 200) return true;
    err = method.substr(0, method.find('?')) + " HTTP " + std::to_string(resp.status);
    return false;
  }
  // The multipart head of one upload: the chat, the caption when there is one, then the file part's header.
  static std::string mediaBody(const std::string& boundary, const std::string& chatId, const std::string& kind,
                               const std::string& name, const std::string& caption) {
    const auto field = [&boundary](const std::string& key, const std::string& value) {
      return "--" + boundary + "\r\nContent-Disposition: form-data; name=\"" + key + "\"\r\n\r\n" + value + "\r\n";
    };
    std::string safeName;
    for (char ch : name) safeName += (ch == '"' || ch == '\r' || ch == '\n' || ch == '\\') ? '_' : ch;
    std::string out = field("chat_id", chatId);
    if (!caption.empty()) out += field("caption", caption);
    return out + "--" + boundary + "\r\nContent-Disposition: form-data; name=\"" + kind + "\"; filename=\"" +
           (safeName.empty() ? std::string("file") : safeName) + "\"\r\nContent-Type: " +
           (kind == "voice" ? "audio/mpeg" : "application/octet-stream") + "\r\n\r\n";
  }
  // One part, at most `copies` times until Telegram takes or refuses it; `err` is what the first try met. Unconfirmed: one of the
  // tries may have brought it there.
  nimbus::net::TgSend sendPart(const std::string& chatId, const nimbus::orch::TelegramPart& p, int copies, std::string& err) {
    using nimbus::net::TgSend;
    bool maybe = false;
    TgSend sent = TgSend::NotSent;
    for (int i = 0; i < copies && sent != TgSend::Refused; ++i) {
      std::string e;
      sent = tryPart(chatId, p, e);
      if (sent == TgSend::Ok) return sent;
      if (err.empty()) err = e;
      maybe = maybe || sent == TgSend::Unconfirmed;
    }
    return maybe ? TgSend::Unconfirmed : sent;
  }
  // As HTML, and plain only when Telegram refuses that (tg_reply_drain.h, the device's rule).
  nimbus::net::TgSend tryPart(const std::string& chatId, const nimbus::orch::TelegramPart& p, std::string& err) {
    return nimbus::net::sendTgPart([&](bool html) {
             const std::string body = "{\"chat_id\":" + jsonNum(chatId) + "," + nimbus::net::kTgNoPreviewJson +
                                      ",\"text\":" + jsonQuote(html ? p.html : p.plain) +
                                      (html ? ",\"parse_mode\":\"HTML\"}" : "}");
             agent::HttpResponse resp;
             nimbus::net::TgSendSeen seen;
             err.clear();
             seen.connected = seen.wroteAll = call("sendMessage", body, resp, err) || resp.status > 0;
             seen.status = resp.status;
             const nimbus::net::TgSend sent = nimbus::net::classifyTgSend(seen);
             if (sent != nimbus::net::TgSend::Ok && err.empty()) err = "sendMessage HTTP " + std::to_string(resp.status);
             return sent;
           });
  }

  bool call(const std::string& method, const std::string& jsonBody,
            agent::HttpResponse& resp, std::string& err, uint32_t timeoutMs = 30000) {
    if (!http_) { err = "no transport"; return false; }
    agent::HttpRequest req;
    req.method = jsonBody.empty() ? "GET" : "POST";
    req.host = "api.telegram.org";
    req.path = "/bot" + token_ + "/" + method;
    req.timeoutMs = timeoutMs;
    if (!jsonBody.empty()) {
      req.headers.push_back({"Content-Type", "application/json"});
      req.body = jsonBody;
    }
    return http_->exec(req, resp, err);
  }

  // The offset and the bot it belongs to, one atomic write: a reader (a restart)
  // never sees the new offset pinned to the old bot.
  void persistOffset() {
    std::string s = std::to_string(offset_) + " " + std::to_string(bot());
    if (serving_) s += " " + std::to_string(serving_) + " " + std::to_string(tries_);
    fsutil::writeFileAtomic(offsetPath_, s);
  }

  // Telegram chat ids are numeric; pass through if it looks numeric, else quote.
  static std::string jsonNum(const std::string& s) {
    bool num = !s.empty();
    for (size_t i = 0; i < s.size(); i++)
      if (!((s[i] >= '0' && s[i] <= '9') || (i == 0 && s[i] == '-'))) num = false;
    return num ? s : jsonQuote(s);
  }
  static std::string jsonQuote(const std::string& s) {
    std::string o = "\"";
    for (char ch : s) {
      switch (ch) {
        case '"': o += "\\\""; break;
        case '\\': o += "\\\\"; break;
        case '\n': o += "\\n"; break;
        case '\r': o += "\\r"; break;
        case '\t': o += "\\t"; break;
        default:
          if ((unsigned char)ch < 0x20) { char b[8]; snprintf(b, sizeof(b), "\\u%04x", ch); o += b; }
          else o += ch;
      }
    }
    o += "\"";
    return o;
  }
  // Very small "find \"key\":\"value\"" extractor (getMe username only).
  static std::string jsonStr(const std::string& body, const std::string& key) {
    const std::string needle = "\"" + key + "\":\"";
    size_t p = body.find(needle);
    if (p == std::string::npos) return std::string();
    p += needle.size();
    size_t e = body.find('"', p);
    return e == std::string::npos ? std::string() : body.substr(p, e - p);
  }

  std::string token_;
  agent::HttpTransport* http_;
  std::string offsetPath_;
  int32_t offset_ = 0;
  // The update (an album: its first and last) that is served now, or that an earlier process ended over (0: none), and how
  // many times it was begun.
  static constexpr int kMaxTries = 2;
  int32_t serving_ = 0, last_ = 0;
  int tries_ = 0;
};

}  // namespace nimbusd

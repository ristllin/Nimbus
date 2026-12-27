#pragma once
#include <string>

#include "nimbus/orch/tg_kinds.h"

// One message of every kind the parser names, as Telegram sends it (lane E2-IN1). Both walks take it: the board's
// (test/test_tg_kinds) and the hosted daemon's (nimbusd/tests/test_tg_kinds.cpp). A new kind without a sample here, or
// without a row in tg_kinds.cpp, stops the build.
namespace tgsamples {

using Kind = nimbus::tg::Attachment::Kind;

struct Sample {
  Kind kind;
  const char* name;
  const char* fields;   // the message's own fields
  const char* reads;    // what the assistant reads of it, when it is words
};
constexpr Sample kSamples[] = {
    {Kind::None, "a text", R"("text":"hello there")", "hello there"},
    {Kind::Document, "a file", R"("document":{"file_id":"D","file_unique_id":"UD","file_name":"notes.txt","mime_type":"text/plain","file_size":9})", ""},
    {Kind::Photo, "a photo", R"("photo":[{"file_id":"P","file_unique_id":"UP","width":800,"height":600,"file_size":9}])", ""},
    {Kind::Voice, "a voice note", R"("voice":{"file_id":"V","file_unique_id":"UV","file_size":9,"duration":2})", ""},
    {Kind::Video, "a video", R"("video":{"file_id":"F","file_unique_id":"UF","file_size":9,"duration":2})", ""},
    {Kind::Sticker, "a sticker", R"("sticker":{"file_id":"S","file_unique_id":"US","emoji":"x","is_video":false})", ""},
    {Kind::Other, "a kind nobody knows", R"("hologram":{"id":"H"})", ""},
    {Kind::Audio, "an audio file", R"("audio":{"file_id":"A","file_unique_id":"UA","title":"Song","file_size":9})", ""},
    {Kind::VideoNote, "a video message", R"("video_note":{"file_id":"N","file_unique_id":"UN","file_size":9,"length":240})", ""},
    {Kind::Animation, "an animation", R"("animation":{"file_id":"G","file_unique_id":"UG","file_size":9},"document":{"file_id":"G","file_unique_id":"UG","file_name":"a.mp4","mime_type":"video/mp4"})", ""},
    {Kind::Location, "a location", R"("location":{"latitude":51.5,"longitude":-0.12})", "[The sender shared a location: 51.5, -0.12]"},
    {Kind::Venue, "a place", R"("venue":{"title":"Blue Cafe","address":"1 High St","location":{"latitude":51.50111,"longitude":-0.12}},"location":{"latitude":51.50111,"longitude":-0.12})",
     "[The sender shared a place: Blue Cafe, 1 High St (51.50111, -0.12)]"},
    {Kind::Contact, "a contact", R"("contact":{"phone_number":"+10000000000","first_name":"Ann","last_name":"Lee"})", "[The sender shared a contact: Ann Lee, +10000000000]"},
    {Kind::Poll, "a poll", R"("poll":{"id":"1","question":"Pizza or pasta?","options":[{"text":"Pizza","voter_count":2},{"text":"Pasta","voter_count":0}]})",
     "[The sender shared a poll: Pizza or pasta? Answers: Pizza (2 votes); Pasta]"},
};
constexpr size_t kSampleCount = sizeof(kSamples) / sizeof(kSamples[0]);
static_assert(kSampleCount == (size_t)Kind::Count, "every kind needs a sample: what the board and a hosted Nimbus do with it is tested");

// One update of a getUpdates page; `extra`: more fields of the message, each with its comma before it.
inline std::string update(int id, const std::string& fields, const std::string& extra = std::string()) {
  return "{\"update_id\":" + std::to_string(id) + ",\"message\":{\"message_id\":" + std::to_string(id) +
         ",\"date\":1792400000,\"chat\":{\"id\":123,\"type\":\"private\"},\"from\":{\"id\":123,\"first_name\":\"Ana\"}," + fields + extra + "}}";
}
inline std::string page(const std::string& updates) { return "{\"ok\":true,\"result\":[" + updates + "]}"; }

inline std::vector<nimbus::tg::Update> parsed(const std::string& updates, int64_t botId = 0) {
  std::vector<nimbus::tg::Update> out;
  bool ok = false, cut = false;
  const std::string body = page(updates);
  if (!nimbus::tg::parseUpdates(body.data(), body.size(), out, ok, cut, botId) || !ok) out.clear();
  return out;
}

}  // namespace tgsamples

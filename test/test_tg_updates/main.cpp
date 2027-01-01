#include <unity.h>

#include <string>

#include "nimbus/tg_updates.h"

using namespace nimbus::tg;

void setUp() {}
void tearDown() {}

static bool parse(const std::string& body, std::vector<Update>& out) {
  bool ok = false, trunc = false;
  bool parsed = parseUpdates(body.data(), body.size(), out, ok, trunc);
  return parsed && ok;
}

// A long message (well past the old 255-char cap) survives intact.
static void test_long_message_not_truncated() {
  std::string big(1200, 'x');
  std::string body =
      "{\"ok\":true,\"result\":[{\"update_id\":42,\"message\":{"
      "\"chat\":{\"id\":123456789},\"from\":{\"first_name\":\"Alex\"},"
      "\"text\":\"" + big + "\"}}]}";
  std::vector<Update> u;
  TEST_ASSERT_TRUE(parse(body, u));
  TEST_ASSERT_EQUAL_INT(1, (int)u.size());
  TEST_ASSERT_EQUAL_INT(1200, (int)u[0].text.size());   // full length, not 255
  TEST_ASSERT_EQUAL_STRING("123456789", u[0].chatId.c_str());
  TEST_ASSERT_EQUAL_STRING("Alex", u[0].from.c_str());
  TEST_ASSERT_EQUAL_INT(42, u[0].updateId);
}

// JSON escapes decode correctly: \n -> newline (was the letter 'n'), \" -> quote,
// \uXXXX -> UTF-8, surrogate pairs -> the astral codepoint.
static void test_escapes_decode() {
  std::string body =
      "{\"ok\":true,\"result\":[{\"update_id\":1,\"message\":{"
      "\"chat\":{\"id\":10},\"text\":\"line1\\nline2 \\\"q\\\" \\u00e9 \\ud83d\\ude80\"}}]}";
  std::vector<Update> u;
  TEST_ASSERT_TRUE(parse(body, u));
  const std::string& t = u[0].text;
  TEST_ASSERT_TRUE(t.find("line1\nline2") != std::string::npos);   // real newline
  TEST_ASSERT_TRUE(t.find('n') == std::string::npos ||             // no bare 'n' from \n
                   t.find("line1\nline2") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("\"q\"") != std::string::npos);          // unescaped quotes
  TEST_ASSERT_TRUE(t.find("\xc3\xa9") != std::string::npos);       // é as UTF-8
  TEST_ASSERT_TRUE(t.find("\xf0\x9f\x9a\x80") != std::string::npos); // 🚀 surrogate pair
}

// Multi-update batch: all parsed, in order.
static void test_multi_update_batch() {
  std::string body =
      "{\"ok\":true,\"result\":["
      "{\"update_id\":5,\"message\":{\"chat\":{\"id\":1},\"text\":\"a\"}},"
      "{\"update_id\":6,\"message\":{\"chat\":{\"id\":2},\"text\":\"b\"}},"
      "{\"update_id\":7,\"message\":{\"chat\":{\"id\":1},\"text\":\"c\"}}]}";
  std::vector<Update> u;
  TEST_ASSERT_TRUE(parse(body, u));
  TEST_ASSERT_EQUAL_INT(3, (int)u.size());
  TEST_ASSERT_EQUAL_INT(5, u[0].updateId);
  TEST_ASSERT_EQUAL_INT(7, u[2].updateId);
  TEST_ASSERT_EQUAL_STRING("c", u[2].text.c_str());
}

// Negative chat id (group) renders exactly.
static void test_negative_group_chat_id() {
  std::string body =
      "{\"ok\":true,\"result\":[{\"update_id\":9,\"message\":{"
      "\"chat\":{\"id\":-1001234567890},\"text\":\"hi\"}}]}";
  std::vector<Update> u;
  TEST_ASSERT_TRUE(parse(body, u));
  TEST_ASSERT_EQUAL_STRING("-1001234567890", u[0].chatId.c_str());
}

// Voice note -> attachment with file_id; text empty.
static void test_voice_attachment() {
  std::string body =
      "{\"ok\":true,\"result\":[{\"update_id\":3,\"message\":{"
      "\"chat\":{\"id\":10},\"voice\":{\"file_id\":\"VOICE123\",\"file_size\":4096}}}]}";
  std::vector<Update> u;
  TEST_ASSERT_TRUE(parse(body, u));
  TEST_ASSERT_EQUAL_INT((int)Attachment::Kind::Voice, (int)u[0].attachment.kind);
  TEST_ASSERT_EQUAL_STRING("VOICE123", u[0].attachment.fileId.c_str());
  TEST_ASSERT_EQUAL_UINT32(4096, u[0].attachment.fileSize);
}

// Document with caption -> attachment metadata + caption text flagged.
static void test_document_with_caption() {
  std::string body =
      "{\"ok\":true,\"result\":[{\"update_id\":4,\"message\":{"
      "\"chat\":{\"id\":10},\"caption\":\"here is the file\","
      "\"document\":{\"file_id\":\"DOC9\",\"file_name\":\"report.pdf\","
      "\"mime_type\":\"application/pdf\",\"file_size\":81234}}}]}";
  std::vector<Update> u;
  TEST_ASSERT_TRUE(parse(body, u));
  TEST_ASSERT_EQUAL_INT((int)Attachment::Kind::Document, (int)u[0].attachment.kind);
  TEST_ASSERT_EQUAL_STRING("DOC9", u[0].attachment.fileId.c_str());
  TEST_ASSERT_EQUAL_STRING("report.pdf", u[0].attachment.fileName.c_str());
  TEST_ASSERT_EQUAL_STRING("application/pdf", u[0].attachment.mime.c_str());
  TEST_ASSERT_EQUAL_UINT32(81234, u[0].attachment.fileSize);
  TEST_ASSERT_EQUAL_STRING("here is the file", u[0].text.c_str());
  TEST_ASSERT_TRUE(u[0].textIsCaption);
}

// Photo array -> the LARGEST rendition is chosen.
static void test_photo_picks_largest_within_budget() {
  std::string body =
      "{\"ok\":true,\"result\":[{\"update_id\":8,\"message\":{"
      "\"chat\":{\"id\":10},\"photo\":["
      "{\"file_id\":\"small\",\"file_size\":100},"
      "{\"file_id\":\"big\",\"file_size\":9000}]}}]}";
  std::vector<Update> u;
  TEST_ASSERT_TRUE(parse(body, u));
  TEST_ASSERT_EQUAL_INT((int)Attachment::Kind::Photo, (int)u[0].attachment.kind);
  TEST_ASSERT_EQUAL_STRING("big", u[0].attachment.fileId.c_str());
}

// A phone photo's full rendition is megabytes - download, base64-in-PSRAM and
// vision tokens all scale with it, for a description a mid-size copy answers
// just as well. So the pick is "largest WITHIN budget", not "largest".
static void test_photo_skips_renditions_over_budget() {
  std::string body =
      "{\"ok\":true,\"result\":[{\"update_id\":8,\"message\":{"
      "\"chat\":{\"id\":10},\"photo\":["
      "{\"file_id\":\"thumb\",\"file_size\":900},"
      "{\"file_id\":\"mid\",\"file_size\":120000},"
      "{\"file_id\":\"huge\",\"file_size\":4000000}]}}]}";
  std::vector<Update> u;
  TEST_ASSERT_TRUE(parse(body, u));
  TEST_ASSERT_EQUAL_STRING("mid", u[0].attachment.fileId.c_str());
  TEST_ASSERT_EQUAL_UINT32(120000, u[0].attachment.fileSize);
}

// Every rendition over budget: take the SMALLEST rather than refuse the photo -
// a legible description beats "I could not look at that".
static void test_photo_all_over_budget_takes_smallest() {
  std::string body =
      "{\"ok\":true,\"result\":[{\"update_id\":8,\"message\":{"
      "\"chat\":{\"id\":10},\"photo\":["
      "{\"file_id\":\"big\",\"file_size\":2000000},"
      "{\"file_id\":\"bigger\",\"file_size\":5000000}]}}]}";
  std::vector<Update> u;
  TEST_ASSERT_TRUE(parse(body, u));
  TEST_ASSERT_EQUAL_STRING("big", u[0].attachment.fileId.c_str());
}

// Telegram may omit file_size. A sizeless rendition must still be usable.
static void test_photo_without_sizes_still_selected() {
  std::string body =
      "{\"ok\":true,\"result\":[{\"update_id\":8,\"message\":{"
      "\"chat\":{\"id\":10},\"photo\":[{\"file_id\":\"nosize\"}]}}]}";
  std::vector<Update> u;
  TEST_ASSERT_TRUE(parse(body, u));
  TEST_ASSERT_EQUAL_INT((int)Attachment::Kind::Photo, (int)u[0].attachment.kind);
  TEST_ASSERT_EQUAL_STRING("nosize", u[0].attachment.fileId.c_str());
}

// With NO size on any rendition there is nothing to compare, so take the LAST -
// Telegram lists them ascending, so that is the full-size one. An earlier
// version fell back to "smallest", which pinned every sizeless photo to the
// ~90px thumbnail: technically a photo, legible to nobody.
static void test_photo_all_sizeless_takes_the_last_not_the_thumbnail() {
  std::string body =
      "{\"ok\":true,\"result\":[{\"update_id\":8,\"message\":{"
      "\"chat\":{\"id\":10},\"photo\":["
      "{\"file_id\":\"thumb\"},{\"file_id\":\"mid\"},{\"file_id\":\"full\"}]}}]}";
  std::vector<Update> u;
  TEST_ASSERT_TRUE(parse(body, u));
  TEST_ASSERT_EQUAL_STRING("full", u[0].attachment.fileId.c_str());
}

// A mix: only some renditions report a size. The sized ones drive the choice.
static void test_photo_mixed_sizes_prefers_a_reported_one_within_budget() {
  std::string body =
      "{\"ok\":true,\"result\":[{\"update_id\":8,\"message\":{"
      "\"chat\":{\"id\":10},\"photo\":["
      "{\"file_id\":\"thumb\",\"file_size\":800},"
      "{\"file_id\":\"nosize\"},"
      "{\"file_id\":\"mid\",\"file_size\":90000}]}}]}";
  std::vector<Update> u;
  TEST_ASSERT_TRUE(parse(body, u));
  TEST_ASSERT_EQUAL_STRING("mid", u[0].attachment.fileId.c_str());
}

// from falls back to username when first_name is absent.
static void test_from_username_fallback() {
  std::string body =
      "{\"ok\":true,\"result\":[{\"update_id\":2,\"message\":{"
      "\"chat\":{\"id\":10},\"from\":{\"username\":\"royd\"},\"text\":\"hi\"}}]}";
  std::vector<Update> u;
  TEST_ASSERT_TRUE(parse(body, u));
  TEST_ASSERT_EQUAL_STRING("royd", u[0].from.c_str());
}

// not-ok body and empty input never crash.
static void test_not_ok_and_empty() {
  std::vector<Update> u;
  bool ok = true, trunc = false;
  TEST_ASSERT_TRUE(parseUpdates("{\"ok\":false}", 12, u, ok, trunc));
  TEST_ASSERT_FALSE(ok);
  TEST_ASSERT_EQUAL_INT(0, (int)u.size());
  ok = true;
  TEST_ASSERT_FALSE(parseUpdates("", 0, u, ok, trunc));
}

// A body cut mid-JSON flags truncatedTail (device re-polls narrow).
static void test_truncated_tail_flagged() {
  std::string body =
      "{\"ok\":true,\"result\":[{\"update_id\":5,\"message\":{\"chat\":{\"id\":1},\"text\":\"unterminat";
  std::vector<Update> u;
  bool ok = false, trunc = false;
  parseUpdates(body.data(), body.size(), u, ok, trunc);
  TEST_ASSERT_TRUE(trunc);
}

// A forwarded message is marked whichever forward field Telegram sent (Bot API 7's
// forward_origin, or the older ones), so a forwarded "/command" can be kept from
// running; the sender's own message is not marked.
static void test_forwarded_is_marked_for_every_forward_field() {
  const char* fields[] = {"\"forward_origin\":{\"type\":\"user\",\"date\":1}",
                          "\"forward_from\":{\"id\":5}", "\"forward_from_chat\":{\"id\":-100}",
                          "\"forward_sender_name\":\"Someone\"", "\"forward_date\":1760000000"};
  for (const char* f : fields) {
    std::string body = std::string("{\"ok\":true,\"result\":[{\"update_id\":7,\"message\":{"
                                   "\"chat\":{\"id\":10},") + f + ",\"text\":\"/update\"}}]}";
    std::vector<Update> u;
    TEST_ASSERT_TRUE_MESSAGE(parse(body, u), f);
    TEST_ASSERT_TRUE_MESSAGE(u[0].forwarded, f);
    TEST_ASSERT_EQUAL_STRING("/update", u[0].text.c_str());
  }
  std::vector<Update> own;
  TEST_ASSERT_TRUE(parse("{\"ok\":true,\"result\":[{\"update_id\":8,\"message\":{"
                         "\"chat\":{\"id\":10},\"text\":\"/update\"}}]}", own));
  TEST_ASSERT_FALSE(own[0].forwarded);
}

// Lane R: the parser keeps the ids, the server date and the album group the archive
// and the album work need, without changing what the turn path receives.
static void test_keeps_message_id_date_and_media_group() {
  std::string body =
      "{\"ok\":true,\"result\":[{\"update_id\":31,\"message\":{\"message_id\":904,"
      "\"date\":1792330000,\"media_group_id\":\"13871452\",\"chat\":{\"id\":5},"
      "\"photo\":[{\"file_id\":\"p\",\"file_size\":100}],\"caption\":\"dinner\"}}]}";
  std::vector<Update> u;
  TEST_ASSERT_TRUE(parse(body, u));
  TEST_ASSERT_EQUAL_INT64(904, u[0].messageId);
  TEST_ASSERT_EQUAL_INT64(1792330000, u[0].date);
  TEST_ASSERT_EQUAL_STRING("13871452", u[0].mediaGroupId.c_str());
  TEST_ASSERT_FALSE(u[0].edited);
  TEST_ASSERT_EQUAL_STRING("dinner", u[0].text.c_str());
}

// An edit keeps its ids and edit time, but no text: the dispatch path must never
// take an edit for a new message.
static void test_edited_message_carries_ids_only() {
  std::string body =
      "{\"ok\":true,\"result\":[{\"update_id\":32,\"edited_message\":{\"message_id\":7,"
      "\"date\":100,\"edit_date\":1792330500,\"chat\":{\"id\":5},\"text\":\"fixed\"}}]}";
  std::vector<Update> u;
  TEST_ASSERT_TRUE(parse(body, u));
  TEST_ASSERT_EQUAL_INT(1, (int)u.size());
  TEST_ASSERT_TRUE(u[0].edited);
  TEST_ASSERT_EQUAL_STRING("5", u[0].chatId.c_str());
  TEST_ASSERT_EQUAL_INT64(7, u[0].messageId);
  TEST_ASSERT_EQUAL_INT64(1792330500, u[0].date);
  TEST_ASSERT_EQUAL_INT(0, (int)u[0].text.size());
  TEST_ASSERT_EQUAL_INT((int)Attachment::Kind::None, (int)u[0].attachment.kind);
}

// Audio, video notes and animations get their own kinds; the caption still reaches
// the turn as text, exactly as before they had a kind.
static void test_more_media_kinds() {
  const char* keys[] = {"audio", "video_note", "animation"};
  const Attachment::Kind kinds[] = {Attachment::Kind::Audio, Attachment::Kind::VideoNote,
                                    Attachment::Kind::Animation};
  for (int i = 0; i < 3; ++i) {
    std::string body = std::string("{\"ok\":true,\"result\":[{\"update_id\":40,\"message\":{"
                                   "\"chat\":{\"id\":5},\"caption\":\"look\",\"") +
                       keys[i] + "\":{\"file_id\":\"f\",\"file_size\":12}}}]}";
    std::vector<Update> u;
    TEST_ASSERT_TRUE(parse(body, u));
    TEST_ASSERT_EQUAL_INT((int)kinds[i], (int)u[0].attachment.kind);
    TEST_ASSERT_EQUAL_STRING("f", u[0].attachment.fileId.c_str());
    TEST_ASSERT_EQUAL_UINT32(12, u[0].attachment.fileSize);
    TEST_ASSERT_EQUAL_STRING("look", u[0].text.c_str());
  }
  // A GIF carries both animation and document: it is an animation, which nobody reads here (E2-IN1; as a document its
  // turn named a path to a film).
  std::string gif = "{\"ok\":true,\"result\":[{\"update_id\":41,\"message\":{\"chat\":{\"id\":5},"
                    "\"animation\":{\"file_id\":\"g\"},\"document\":{\"file_id\":\"g\"}}}]}";
  std::vector<Update> u;
  TEST_ASSERT_TRUE(parse(gif, u));
  TEST_ASSERT_EQUAL_INT((int)Attachment::Kind::Animation, (int)u[0].attachment.kind);
  TEST_ASSERT_EQUAL_STRING("g", u[0].attachment.fileId.c_str());
}

// Lane D (albums as one turn): a Telegram album is several updates that share a
// media_group_id, with the caption on the first item only. The parser keeps, per
// item: the group id, the server date, the chosen rendition's pixel size and its
// file_unique_id (the duplicate guard's content key and the files-store hand-off),
// in wire order. Each item offers three renditions; the largest within the budget is
// chosen, as for a single photo.
static std::string albumItem(int uid, int mid, const char* tag, const char* caption) {
  std::string cap = caption ? std::string(",\"caption\":\"") + caption + "\"" : std::string();
  return std::string("{\"update_id\":") + std::to_string(uid) + ",\"message\":{\"message_id\":" +
         std::to_string(mid) + ",\"date\":1792400000,\"media_group_id\":\"13900001\"," +
         "\"chat\":{\"id\":77,\"type\":\"private\"},\"from\":{\"id\":77,\"first_name\":\"Ana\"}," +
         "\"photo\":[{\"file_id\":\"" + tag + "_s\",\"file_unique_id\":\"U" + tag + "s\",\"width\":90," +
         "\"height\":68,\"file_size\":1500},{\"file_id\":\"" + tag + "_m\",\"file_unique_id\":\"U" + tag +
         "m\",\"width\":320,\"height\":240,\"file_size\":21000},{\"file_id\":\"" + tag +
         "_l\",\"file_unique_id\":\"U" + tag + "l\",\"width\":1280,\"height\":960,\"file_size\":170226}]" +
         cap + "}}";
}

static void test_album_fixture_keeps_group_date_size_and_unique_id() {
  const std::string body = "{\"ok\":true,\"result\":[" + albumItem(501, 41, "a", "All of this for dinner") +
                           "," + albumItem(502, 42, "b", nullptr) + "," + albumItem(503, 43, "c", nullptr) +
                           "]}";
  std::vector<Update> u;
  TEST_ASSERT_TRUE(parse(body, u));
  TEST_ASSERT_EQUAL_INT(3, (int)u.size());
  const char* tags[] = {"a", "b", "c"};
  for (int i = 0; i < 3; ++i) {
    TEST_ASSERT_EQUAL_INT32(501 + i, u[i].updateId);
    TEST_ASSERT_EQUAL_INT64(41 + i, u[i].messageId);
    TEST_ASSERT_EQUAL_INT64(1792400000, u[i].date);
    TEST_ASSERT_EQUAL_STRING("13900001", u[i].mediaGroupId.c_str());
    TEST_ASSERT_EQUAL_STRING("77", u[i].chatId.c_str());
    TEST_ASSERT_EQUAL_INT((int)Attachment::Kind::Photo, (int)u[i].attachment.kind);
    TEST_ASSERT_EQUAL_STRING((std::string(tags[i]) + "_l").c_str(), u[i].attachment.fileId.c_str());
    TEST_ASSERT_EQUAL_STRING((std::string("U") + tags[i] + "l").c_str(), u[i].attachment.fileUniqueId.c_str());
    TEST_ASSERT_EQUAL_UINT32(1280, u[i].attachment.width);
    TEST_ASSERT_EQUAL_UINT32(960, u[i].attachment.height);
    TEST_ASSERT_EQUAL_UINT32(170226, u[i].attachment.fileSize);
  }
  // The caption rides the first item only; it is the item's text, at full length.
  TEST_ASSERT_TRUE(u[0].textIsCaption);
  TEST_ASSERT_EQUAL_STRING("All of this for dinner", u[0].text.c_str());
  TEST_ASSERT_EQUAL_INT(0, (int)u[1].text.size());
  TEST_ASSERT_EQUAL_INT(0, (int)u[2].text.size());
}

// A single photo from a fresh chat has no group id: the field stays empty (the
// batcher then treats it as a one-item album).
static void test_single_photo_has_no_group_id() {
  const std::string body =
      "{\"ok\":true,\"result\":[{\"update_id\":9,\"message\":{\"message_id\":1,\"date\":1792400100,"
      "\"chat\":{\"id\":5},\"photo\":[{\"file_id\":\"p\",\"file_unique_id\":\"Up\",\"width\":800,"
      "\"height\":600,\"file_size\":90000}]}}]}";
  std::vector<Update> u;
  TEST_ASSERT_TRUE(parse(body, u));
  TEST_ASSERT_EQUAL_INT(0, (int)u[0].mediaGroupId.size());
  TEST_ASSERT_EQUAL_STRING("Up", u[0].attachment.fileUniqueId.c_str());
  TEST_ASSERT_EQUAL_UINT32(800, u[0].attachment.width);
}

// Documents and voice notes carry their file_unique_id too; a body without the field
// (older fixtures, injected test pages) leaves it empty rather than failing.
static void test_document_and_voice_unique_ids() {
  const std::string body =
      "{\"ok\":true,\"result\":["
      "{\"update_id\":11,\"message\":{\"chat\":{\"id\":5},\"document\":{\"file_id\":\"d\","
      "\"file_unique_id\":\"Ud\",\"file_name\":\"menu.pdf\",\"mime_type\":\"application/pdf\"}}},"
      "{\"update_id\":12,\"message\":{\"chat\":{\"id\":5},\"voice\":{\"file_id\":\"v\","
      "\"file_unique_id\":\"Uv\",\"file_size\":9000}}},"
      "{\"update_id\":13,\"message\":{\"chat\":{\"id\":5},\"voice\":{\"file_id\":\"w\"}}}]}";
  std::vector<Update> u;
  TEST_ASSERT_TRUE(parse(body, u));
  TEST_ASSERT_EQUAL_STRING("Ud", u[0].attachment.fileUniqueId.c_str());
  TEST_ASSERT_EQUAL_UINT32(0, u[0].attachment.width);
  TEST_ASSERT_EQUAL_STRING("Uv", u[1].attachment.fileUniqueId.c_str());
  TEST_ASSERT_EQUAL_STRING("", u[2].attachment.fileUniqueId.c_str());
}

// A tap on a button (lane E2-ASK2): its own fields, and nothing a message path would take for a person's words.
static void test_a_tap_is_no_message() {
  const std::string body =
      "{\"ok\":true,\"result\":["
      "{\"update_id\":21,\"callback_query\":{\"id\":\"987654321987\",\"from\":{\"id\":42,\"first_name\":\"Ann\"},"
      "\"message\":{\"message_id\":7,\"date\":1792400100,\"chat\":{\"id\":42,\"type\":\"private\"},\"text\":\"/clear yes\"},"
      "\"chat_instance\":\"1\",\"data\":\"a5:abcdefgh\"}},"
      "{\"update_id\":22,\"callback_query\":{\"id\":\"1\",\"from\":{\"id\":42},\"message\":{\"message_id\":8,"
      "\"chat\":{\"id\":-100,\"type\":\"supergroup\"}},\"data\":\"a5:abcdefgh\"}},"
      "{\"update_id\":23,\"callback_query\":{\"id\":\"2\",\"from\":{\"id\":43},\"inline_message_id\":\"x\"}},"
      "{\"update_id\":24,\"message\":{\"message_id\":9,\"chat\":{\"id\":42},\"text\":\"hi\"}}]}";
  std::vector<Update> u;
  TEST_ASSERT_TRUE(parse(body, u));
  TEST_ASSERT_EQUAL_INT(4, (int)u.size());
  TEST_ASSERT_NOT_NULL(u[0].tap.get());
  TEST_ASSERT_TRUE(u[0].text.empty() && u[0].chatId.empty() && u[0].from.empty() && u[0].messageId == 0);
  TEST_ASSERT_EQUAL_STRING("987654321987", u[0].tap->id.c_str());
  TEST_ASSERT_EQUAL_STRING("a5:abcdefgh", u[0].tap->data.c_str());
  TEST_ASSERT_EQUAL_STRING("42", u[0].tap->chatId.c_str());
  TEST_ASSERT_TRUE(u[0].tap->messageId == 7 && u[0].tap->byItsPerson());
  TEST_ASSERT_FALSE(u[1].tap->byItsPerson());   // a group, also when its person is the owner
  TEST_ASSERT_FALSE(u[2].tap->byItsPerson());   // no message of ours
  TEST_ASSERT_TRUE(u[3].tap == nullptr && u[3].text == "hi");
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_a_tap_is_no_message);
  RUN_TEST(test_long_message_not_truncated);
  RUN_TEST(test_escapes_decode);
  RUN_TEST(test_multi_update_batch);
  RUN_TEST(test_negative_group_chat_id);
  RUN_TEST(test_voice_attachment);
  RUN_TEST(test_document_with_caption);
  RUN_TEST(test_photo_picks_largest_within_budget);
  RUN_TEST(test_photo_skips_renditions_over_budget);
  RUN_TEST(test_photo_all_over_budget_takes_smallest);
  RUN_TEST(test_photo_without_sizes_still_selected);
  RUN_TEST(test_photo_all_sizeless_takes_the_last_not_the_thumbnail);
  RUN_TEST(test_photo_mixed_sizes_prefers_a_reported_one_within_budget);
  RUN_TEST(test_from_username_fallback);
  RUN_TEST(test_not_ok_and_empty);
  RUN_TEST(test_truncated_tail_flagged);
  RUN_TEST(test_forwarded_is_marked_for_every_forward_field);
  RUN_TEST(test_keeps_message_id_date_and_media_group);
  RUN_TEST(test_edited_message_carries_ids_only);
  RUN_TEST(test_more_media_kinds);
  RUN_TEST(test_album_fixture_keeps_group_date_size_and_unique_id);
  RUN_TEST(test_single_photo_has_no_group_id);
  RUN_TEST(test_document_and_voice_unique_ids);
  return UNITY_END();
}

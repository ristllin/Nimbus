#pragma once
// tx/photo_text.h - the words of a photo's line when the photo is not attached to a request
// (tx::photoStub, lane E2-FIX4). Model text: the catalog reads every literal of this file
// (tools/release_gate/gen_model_text_catalog.py, engine 2, class stubs).
namespace nimbus {
namespace orch {
namespace tx {

// After '[photo p<ref> <when>: ' (and the photo's note and '; ' when one is stored).
inline constexpr char kPhotoNotAttached[] = "shown earlier in this conversation; not attached to this request";
// Only when the engine has bound the view tool: '; view id=p<ref> shows it again'.
inline constexpr char kPhotoViewOpen[] = "; view id=p";
inline constexpr char kPhotoViewClose[] = " shows it again";
// Lane E2-P-PHOTO (PC-0231): a head without image input, for a photo with no stored description.
inline constexpr char kPhotoNoSight[] = "this model cannot see photos";
// Lane E2-P-PHOTO (PC-0232): a photo the provider refused (its format) in this conversation.
inline constexpr char kPhotoRefused[] = "the provider refused this photo, so it is not attached";
// Lane E2-REP4 (PC-0273): past what the model's table row takes in one request (its photo count, the
// formats or the size it accepts), so the provider is never sent a request it refuses.
inline constexpr char kPhotoOverLimit[] = "over the model limit";
// Lane E2-SAY1 (PC-0804): behind a photo's note that a later turn's line shows only in part.
inline constexpr char kPhotoNoteCut[] = " (description cut)";
// Lane E2-ALB1 (PC-0700): the label directly before each picture a request carries: "[photo 2 of 3]" (its place in its
// message); "[photo p<ref> 2 of 3]" before a viewed one where its wire puts the pictures after the round's results.
// Claude Haiku named an album in the wrong order in 5 of 60 tries while the labels stood only in the message's text, in
// 0 of 60 with this one (lanes/E2-ALB1/PROGRESS.md; Anthropic's vision page advises a short label before each picture).
inline constexpr char kPhotoLabel[] = "[photo ";
// Lane E2-ALB1 (list item 24; PC-0700): a picture the device refused before any request, in its message's text after the
// picture's tag: "[image 1/1 ref=...] (not shown to you: this picture <why>. The person can send <what>)"
// (tx::photoNotShown; every figure is the limit's own constant). Before: "(could not be fetched: too large)" and "(not
// read: too large)". After the first gpt-5.6-luna worked 11 rounds on a board and named a number (lanes/E2-BRD610);
// three tries with the second did not repeat it, so the words are not proven its cause (lanes/E2-ALB1/PROGRESS.md).
inline constexpr char kNotShown[] = "not shown to you: this %s is ";   // picture or file, then the reason
inline constexpr char kNotShownPicture[] = "picture";
inline constexpr char kNotShownFile[] = "file";
inline constexpr char kNotShownLarge[] = "over %u KB, the most the device takes";
inline constexpr char kNotShownBytes[] = "past the %u MB one message can show";
inline constexpr char kNotShownCount[] = "past the %u one message can show";
inline constexpr char kNotShownFormat[] = "no JPEG, PNG, WebP or GIF";
inline constexpr char kNotShownAnimated[] = "an animated GIF";
inline constexpr char kNotShownCan[] = ". The person can send ";
inline constexpr char kNotShownPhotoOrSmaller[] = "it as a photo, not as a file, or a smaller one";
inline constexpr char kNotShownAsPhoto[] = "it as a photo, not as a file";
inline constexpr char kNotShownAlone[] = "it in a message of its own";
inline constexpr char kNotShownStill[] = "a still picture of it";
inline constexpr char kNotShownSmaller[] = "a smaller one";
// Lane E2-IN1 (PC-0820): after why a photo could not be read in words, where nothing reads it later (a hosted instance).
inline constexpr char kPhotoSendAgain[] = "; it is not read again by itself. The person can send it again";

}  // namespace tx
}  // namespace orch
}  // namespace nimbus

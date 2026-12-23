#pragma once
#include <ArduinoJson.h>

#include <string>
#include <vector>

#include "nimbus/harness/http.h"
#include "nimbus/harness/providers.h"
#include "nimbus/orch/transcript.h"
#include "nimbus/orch/turn_images.h"

// image_parts - the head renderers' half of R1 (photos to the head as images,
// nimbus/orch/turn_images.h). INTERNAL to the provider files, like wire.h.
//
// One seeded user message carries the photos: the newest user message of the
// request (the later user messages of a tool loop carry tool results only). Each
// photo is preceded by a one-line text part naming its label, so the head can tell
// which ref is which, and the turn text comes last. No image part carries
// cache_control: the moving cache point stays on the last text block, after the
// photos, so a later round reads them from the provider's cache as part of the prefix.
//
// An earlier photo comes back as pixels through image.look (the turn's `looked`
// photos): Anthropic in the tool result itself ([text, image]), OpenAI and Mistral in
// one user message right after the round's results ([label, image] per photo). A host
// that cannot see images reads a caption answering the head's question instead (made
// once, on first use), so a failover between hosts never shows a blind host a photo
// it cannot read or hides one from a host that can.
//
// The bytes never become a JSON string: the part carries a marker (TurnImages::
// marker) and spliceAll() cuts it out of the serialized body and records a splice
// (http.h BodySplice) that the transport base64-encodes slice by slice at send time.
namespace agent {
namespace providers {
namespace imageparts {

enum class Dialect : uint8_t { Anthropic, OpenAIResponses, MistralChat };

// OpenAI's image detail for the head: labels, receipts and screens need the high one.
inline constexpr const char* kOpenAIDetail = "high";

// The image set this request shows as parts: the transcript's, when this host's
// model takes image input and no provider refused the parts this turn. nullptr =
// render the turn blind (userText below).
nimbus::orch::TurnImages* shown(const nimbus::orch::Transcript& tr, const std::string& host,
                                const std::string& model);

// The seeded user text a request renders: unchanged when it shows the photos (or
// the turn has none), else with each photo's attached label replaced by its machine
// transcription (made once, on first use).
std::string userText(const nimbus::orch::Transcript& tr, const std::string& text, bool showing);

// Rewrite the seeded user message `m` (its "content" a string, or text blocks) as
// [label, image, label, image, ..., the turn text] in the dialect's part shapes.
void putParts(ArduinoJson::JsonObject m, const nimbus::orch::TurnImages& imgs, Dialect d);

// After serialization: cut every inline image's marker out of `body` and record its
// splice (http.h BodySplice): the seeded photos when `photos` (strict: false, err set,
// when one is missing, since the request would carry the photo's label but not the
// photo), and every occurrence of each looked photo's marker (a round folded away shows
// none). nullptr = nothing to splice.
bool spliceAll(std::string& body, const nimbus::orch::TurnImages* imgs, bool photos, BodySplices& out,
               std::string& err);

// ---- image.look: an earlier photo shown again -----------------------------------
// Does a request on this host show images this turn (its model takes image input and
// no provider refused them)? The looked photos follow the same rule as the seeded ones.
bool sees(const nimbus::orch::Transcript& tr, const std::string& host, const std::string& model);

// One request's rendering of image.look results: each looked photo is attached once per
// request, at its first result (Anthropic inside that tool result; OpenAI and Mistral in
// one user message after the round's results, putMessage); a later look at the same
// photo says it is above, so a marker is never written twice. A host that cannot see
// images reads the caption step's answer instead (made once).
class LookRender {
 public:
  enum class Show : uint8_t { NotALook, Text, Attach };
  LookRender(const nimbus::orch::Transcript& tr, bool sees, Dialect d);
  // The rendering of transcript entry `result`: NotALook, or its words in `text` and
  // Attach (photo `j` goes with it) or Text (words only).
  Show render(const nimbus::orch::TranscriptItem& result, std::string& text, size_t& j);
  // Anthropic: the tool_result's content as [text, image j].
  void putResult(ArduinoJson::JsonObject toolResult, const std::string& text, size_t j) const;
  // OpenAI and Mistral: the round's attached photos as one user message, [label, image]
  // each (nothing when the round attached none).
  void putMessage(ArduinoJson::JsonArray msgs);

 private:
  nimbus::orch::TurnImages* imgs;
  bool sees;
  Dialect d;
  std::vector<size_t> attached;   // looked photos already in this request
  std::vector<size_t> pending;    // this round's, for putMessage
};

// A 200 answer to a request that showed the turn's photos: the head has seen them
// (every wire path treats only 200 as success).
void noteSent(nimbus::orch::TurnImages* imgs, int httpStatus);

// A refusal of the image parts themselves (HTTP 400/422 naming the image, or 413:
// the request was too large to take): the round is re-sent with the transcriptions.
bool refusedImages(int httpStatus, const std::string& errText);

// The step's one blind retry after refusedImages: marks the set refused by `host` for
// the rest of the turn ("" = every host) and logs it. Returns true when the caller
// should re-send. Another host a failover reaches still gets the pixels.
bool rejectAndRetry(nimbus::orch::TurnImages* imgs, const char* who, int httpStatus, const std::string& host = "");
// A request that overflowed the provider's window: `host` reads the turn's photos as their
// transcriptions from here on. Returns about what that frees: the photos' window cost
// (photoTokens, by the host's dialect) at the budget's 4 bytes per token, 0 when no photo
// was being shown.
size_t readAsText(nimbus::orch::TurnImages* imgs, const std::string& host);

// ---- what a photo costs in the window (v5.1.2) -----------------------------------
// The window tokens one photo takes on a host, from its pixel size (nimbus/orch/
// image_dims.h; each provider counts an image by its pixels, not its bytes):
//   Anthropic: the long edge scaled to 1,568 px, then width x height / 750, at most 1,600;
//   OpenAI (detail high): fit in 2,048 px, the short side scaled to 768, 85 + 170 per
//     512 px tile;
//   Mistral: the long edge scaled to 1,540 px, one token per 16 px patch plus one per row;
//   a size that cannot be read, or any other host: one token per 3 bytes.
uint32_t photoTokens(const nimbus::orch::TurnImage& img, Dialect d);
// The photos a request shows: the seeded ones when `photos`, the looked ones when `looked`.
uint32_t photoTokens(const nimbus::orch::TurnImages* imgs, bool photos, bool looked, Dialect d);
// The text budget of a round: the request budget less its photos' tokens at its nominal
// bytes per token, in whole KB (the refusal states whole KB), and never under the budget
// every head had in v5.1.1 (kWireBodyMax, or the budget itself when smaller). With no photo,
// the request budget itself.
size_t photoTextBudget(const nimbus::orch::RequestBudget& b, uint32_t tokens);
// Log the decision a photo-fit refusal ends in: the photos are read as text on `host`
// for the rest of the turn ("transcribed: did not fit the <host> time window"). Returns
// what readAsText returns.
size_t transcribeForTime(nimbus::orch::TurnImages* imgs, const std::string& host);

// The turn input for a request path that cannot show photos (a single-shot head):
// the photos of the turn in flight read as their machine transcriptions.
std::string blindInputs(const std::string& inputs);

// One head loop's photos: seeds `tr` with the turn's set (activeTurnImages) and, when
// the loop ends, queues the deletion of what it uploaded (deleted later, one at a
// time, by deletePendingUploads on the device's idle step, so no reply waits on it).
class LoopImages {
 public:
  explicit LoopImages(nimbus::orch::Transcript& tr);
  ~LoopImages();
  LoopImages(const LoopImages&) = delete;
  LoopImages& operator=(const LoopImages&) = delete;
 private:
  nimbus::orch::Transcript& tr_;
};

// ---- upload once (the provider's Files API) -----------------------------------------
// The beta Anthropic's Files API and a file image source need.
inline constexpr const char* kAntFilesBeta = "files-api-2025-04-14";
// Upload every inline photo of `imgs` once (POST /v1/files, multipart, the raw
// bytes spliced): each round then references it by file_id instead of re-sending
// it. Direct keys only (a router head stays inline). A failed upload leaves that
// photo inline (logged). Returns the count uploaded.
// `pendingMax`: the deletions already queued past which the set stays inline (engine 1: 32; engine 2: kMaxPendingDeletes).
// `expiryS`: when the provider deletes the upload by itself (engine 1: kUploadExpiryS; engine 2: kUploadExpiryE2S).
// `home` (E2-PHO2): the account they go to (photoHomeOf); its queue alone is counted against pendingMax.
int antUploadImages(const ProviderDeps& pd, nimbus::orch::TurnImages& imgs, size_t pendingMax = 32, int* lastStatus = nullptr,
                    uint32_t expiryS = 2u * 60u * 60u, uint8_t home = 0);
// A serialized request carries a file image source (it needs kAntFilesBeta): the
// turn's photos, a re-attached history photo or a looked photo by file_id.
bool bodyHasFileRef(const std::string& body);

// ---- re-attach (Anthropic): recent photos ride their history message -------------
// A photo uploaded once in its turn keeps its file id after the turn (RAM, bounded),
// and while its label is in the history window it rides its ORIGINAL history message
// as a file reference: [label, image, ..., the message text], the text block last (it
// keeps the message's cache point), so every later turn sends the same bytes for that
// message and the cached prefix holds across turns. A photo whose id is no longer kept
// (a restart, the bound, an hour unused) renders as its label only; the head can still
// image.look it. Kept ids belong to the chat they were uploaded in. The device's idle
// step deletes an id unused for kKeptUploadIdleMs or near the provider's expiry
// (providers.h keptUploadsDue / tendKeptUploads), and every upload asks the provider to
// delete it by itself after kUploadExpiryS, so one a restart left behind (the ids live
// in RAM) is gone by then.
inline constexpr size_t kMaxFileRefs = 16;
// Engine 2's kept ids (keepFileId), the same on the device and hosted. At the bound the uploading chat's own longest unused
// goes first, so one chat's album never evicts another chat's photos in view (E2-Z45 item 10).
// E2-PHO1: every earlier photo of a live chat goes by its id (20 in view beside a 10-photo album): 48.
// E2-PHO2: of each home (providers.h photoHomeOf): a chat that moved to another provider needs both sets.
// E2-PHO4: and 96 of all homes together. Both are what one head.json names (tx::kHeadMaxKeptIds, two lists), so a restart
// forgets no copy and /clear deletes every one.
inline constexpr size_t kMaxChatFileRefs = 48, kMaxAllFileRefs = 96;
inline constexpr uint32_t kKeptUploadIdleMs = 60u * 60u * 1000u;   // the longest cache TTL
inline constexpr uint32_t kUploadExpiryS = 2u * 60u * 60u;         // the API takes 3,600 or more
// Lane E2-FIX610 (the owner's rule, 21 Dec 2026): engine 2's copy of a photo lives until the photo leaves the conversation,
// at most 30 days (the API takes up to 90). An id is dropped for its age only, 20 minutes before that expiry, never for
// idleness: the first message after a break names the copies it has instead of uploading up to 20 photos again. What ends a
// copy sooner: a compaction that took the photo (keepOnlyRefs), its place in the table (the longest unused), a photo no
// longer on the card, a 404, a /clear, a chat that lost its access.
inline constexpr uint32_t kUploadExpiryE2S = 30u * 24u * 60u * 60u;
inline constexpr uint32_t kKeptIdIdleE2Ms = (kUploadExpiryE2S - 20u * 60u) * 1000u;
// E2-PHO4: through the Cumulo router a copy ends 28 days after its upload (the router's own expiry).
inline constexpr uint32_t kUploadExpiryRouterS = 28u * 24u * 60u * 60u;
// Ages are unsigned differences of the 32-bit uptime clock, right up to 49.7 days (never read as signed: 30 days are past
// 2^31 ms). An id past its age has 19 days to be seen by an idle step or a turn; openIds asks the wall clock besides.
static_assert(uint64_t(kUploadExpiryE2S) * 1000u + 10ull * 86400u * 1000u < (1ull << 32), "an age must not pass the clock's wrap");
// The chat the head loop in flight serves (its prompt's per-chat cache key) and its
// clock: an upload is kept for that chat and re-attached only in its turns, so a label
// typed in another chat never shows that chat a photo it was not sent.
void setLoopChat(const std::string& chatKey, uint32_t nowMs = 0);
// The kept file id of photo `ref` for the loop's chat ("" = none).
std::string fileRefFor(const std::string& ref);
// Re-attach the kept photos of the first `count` messages (the history). Returns the
// images added.
int reattachHistory(ArduinoJson::JsonArray messages, size_t count);
// The set's looked photos with a kept id ride as that file reference (no bytes re-sent).
void useFileRefs(nimbus::orch::TurnImages& imgs);
// The provider refused a request that carried kept ids (a changed key, an expired
// file): delete the one its error names, or all when it names none (a gone id settles
// as 404), and clear the looked photos' ids, so the round is re-sent without them.
void forgetFileRefs(nimbus::orch::TurnImages* imgs = nullptr, const std::string& errText = "");
// Queue the deletion of every kept id.
void dropFileRefs();
size_t fileRefCount();
// A refusal of a file reference itself (HTTP 400/404 naming a file).
bool refusedFileRefs(int httpStatus, const std::string& errText);

// ---- engine 2: a photo's file id across turns (lane RB-W1b) -----------------------------
// The same kept ids, keyed by chat explicitly (engine 2 has no loop in flight to read it from).
// heldFileId: the kept id of photo `ref` in chat `chatKey` only while the provider still holds
// it (younger than its expiry less 20 minutes, the rule the idle step deletes by); "" otherwise, and an id past that is forgotten (its deletion queued).
// The plain wire then sends the photo's bytes inline when it has them, else its stub line: never
// a reference the provider would refuse. Each answer counts as a use.
std::string heldFileId(const std::string& chatKey, const std::string& ref, uint32_t nowMs, const KeptRenew& renew = KeptRenew{});
// Keep an id engine 2 uploaded for photo `ref` in chat `chatKey` (a later upload of the same
// photo replaces it; the bound of kMaxFileRefs drops the longest unused).
// E2-PHO1: false when the table holds only ids the photo turn in flight names (nothing evicted, the id not kept).
bool keepFileId(const std::string& chatKey, const std::string& ref, const std::string& id, uint32_t nowMs, bool pin = true);
// E2-PHO1 (review 1): pin every kept id of `chatKey` among `refs` (the turn's photos in view, at its open, before any
// render) for the photo turn in flight: none of them is evicted while the turn names them.
void pinFor(const std::string& chatKey, const std::vector<std::string>& refs);
// E2-PHO1: the photo turn in flight (TurnPhotoIds::begin; 0 at its end): ids it names are pinned.
void setPhotoTurn(bool on);
// E2-PHO1 (no decision by a message's words): a 404 on a request that named file ids (`named`, the render's): the
// provider does not hold one. (E2-PHO4: so says the Cumulo router too, by its two typed reasons: the engine's lostIds.)
// Every id the request named is forgotten, by the status alone (no word of the answer is read); the next render uploads those photos again from their card copies. Any other status: false (a 400, 413 or 422 on a request with
// photos is the engine's one photo check). forgetFileIds forgets the given ids of `chatKey` (their deletion queued).
bool forgetFileIdsOn404(const std::string& chatKey, const std::vector<std::string>& named, int httpStatus);
void forgetFileIds(const std::string& chatKey, const std::vector<std::string>& ids);
// E2-PHO1: the chat's kept ids as head.json keeps them (tx::HeadState::keptIds, "<ref> <id> <epoch kept> <epoch
// used> <mark> <home>", home by home, at most 48 of each, the most recently used first; the clock unset: none; an entry
// longer than head.json holds: left out), and back after a restart, once a boot for each chat (after it the table is the
// truth): an entry the table lacks and the provider still holds (by the same age rule) is kept again with its ages, into
// free slots of its home only (never evicting), in the record's order; one with no slot is deleted at the provider (its
// photo is uploaded again when it is next in view, and the old copy would stay for days), and so is one whose photo has a
// newer copy. The mark is required: a hash of the account of the upload (its host, base path and key) and of its lifetime;
// openIds lets go the ids of another account of the home it opens. v6.1.0 wrote no home (Anthropic's); it reads its own
// entries of this form and skips another home's by the mark. An entry with no mark (a build whose uploads lived 2 hours) or
// of a home this release does not know is left out: never named, nothing asked for it; its copy goes at its own expiry.
std::vector<std::string> keptIdsRecord(const std::string& chatKey, uint32_t nowMs, uint64_t epochNow);
void restoreKeptIds(const std::string& chatKey, const std::vector<std::string>& record, uint32_t nowMs, uint64_t epochNow);
// Lane E2-FIX610: the conversation `chatKey` is over (a /clear, a chat that lost its access): the deletion of every copy
// it has at the provider is queued now, the table's and those only its head.json names (`record`: a restart leaves them
// there until the chat's next turn; past their expiry they are skipped). Returns how many.
int dropChatFileIds(const std::string& chatKey, const std::vector<std::string>& record, uint32_t nowMs, uint64_t epochNow);
// Where a head's uploads go, as a hash: its host, base path and key (v6.1.0's formula: head.json's marks stay good).
uint32_t accountOf(const std::string& host, const std::string& basePath, const std::string& key);
// The ids for a turn on a head with a home (photoHomeOf), before any is named or uploaded, the clock set or not: from here
// on that home's are named, kept and given room (`account`: accountOf). A changed key: no id is named again,
// and each is deleted under the new key. Files belong to the workspace or project, not to the key: another key of the same
// one deletes them; one of another is answered 404, and its copies go at their expiry. And an id the wall clock says is
// past its age is dropped, whatever the uptime clock did meanwhile. Uploads the home closed (401, 403, 404, 405, a full
// store) and photos it refused by themselves are asked for again after another key there, or a day (each home's own: a turn
// on the other one changes nothing).
struct OpenIds {
  uint8_t home = 0;
  uint32_t account = 0;
  uint32_t lifeMs = 0;   // the provider's cache life on this head (plain::cacheLifeS)
  uint32_t nowMs = 0;
  uint64_t epoch = 0;
  const std::string* key = nullptr;   // E2-PHO3: the head's key (read in the call): the copies after the reply go up with no other
};
void openIds(const OpenIds& o);
// E2-PHO3, at the open of a turn whose photos may go by id (after openIds): the forms of its photos (TurnPhotoIds) by the
// limits of the home's provider row, `inView` being the stored bytes of the photos in view together. True: they are bytes in
// every request and no copy is made of them.
bool openForms(uint32_t inView);
// E2-PHO3: the photos of a chat's last turn that a later request will name by a copy, to be uploaded once the reply is out.
// In memory only: after a restart the next message sends such a photo as bytes, and its copy follows that reply.
struct WantedCopies {
  uint8_t home = 0;
  size_t next = 0;                 // the first not looked at yet
  std::vector<std::string> refs;   // the photos in view (each keeps its place in the table while the copies are made)
};
// A copy may be made now: one is wanted, and its home is not waiting after a failure (a deletion's wait counts too).
bool copyDue(const WantedCopies& w, uint32_t nowMs);
// One upload (a photo that has its copy, was refused, or cannot be read is passed over). True: a copy was made and its id
// kept. A 429 or a 5xx: it stays wanted, and the home waits. No answer: the home waits, and the photo is passed over until
// the next turn wants it (the provider may hold a file nobody can name). Another key by now: the list ends (the copy would be
// let go at the next turn, which notes the photos anew).
bool copyStep(WantedCopies& w, const std::string& chatKey, const PhotoIo& io, uint32_t nowMs);
// The home in force takes no uploads now: the turn sends its photos as a head with no home does.
bool uploadsClosed();
// An id was kept since the last call: head.json does not name it yet.
bool takeFreshIds();
// Photo `ref` of chat `chatKey` is gone from the device: its copies go, at every home.
void dropPhoto(const std::string& chatKey, const std::string& ref);
// E2-PHO2: the head (a hash of its host and model) that names file ids and did not know its model the last time; 0: none. Its
// next 404 is asked once more with the photos as their lines before any id is taken as lost.
inline uint32_t goneHead = 0;
// The photos of chat `chatKey` that can still be images are `refs` (its messages after the newest summary): every other
// id it holds, at every home, is dropped, its copy deleted. Returns how many.
int keepOnlyRefs(const std::string& chatKey, const std::vector<std::string>& refs);
#ifndef ARDUINO
// Host tests: the two limits of every provider row, in KB (-1: the row's).
void setPhotoLimitsForTest(int stayKB, int firstKB);
// Host tests: a power cut loses the RAM table and the delete queue together.
void loseKeptIdsForTest();
// Host tests: an id kept by engine 1's path (its 60-minute idle rule and its delete bound of 32).
void keepEngine1RefForTest(const std::string& chatKey, const std::string& ref, const std::string& id, uint32_t nowMs);
#endif

}  // namespace imageparts
}  // namespace providers
}  // namespace agent

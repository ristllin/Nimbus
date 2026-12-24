#pragma once
// plain/photo_sight.h - does a model take photos (lane E2-FBK1)? One answer for every place engine 2 asks: the message's
// parts, a fall-back's target and the request's own row (plain_route.cpp). Before, the message went by the provider's list
// and the request by the compiled table alone: a model only the list knows was chosen for its eyes and read "this model
// cannot see photos" in place of each one (24 Dec 2026, zai-glm-5-4 at Mistral as the backup).
#include <cstdint>
#include <string>

namespace agent {
namespace plain {

// In this order: a refusal remembered within the last day (below); the provider's own list where it says yes or no
// (orch::listedImageInput); the model's own row in the compiled table (tools/model_caps/models.toml); the name rule
// (orch::headTakesImages). "cumulo": the provider and model its selector names, asked the same way. `nowMs`: the
// platform's clock, or the turn's start on it (0: not known, no refusal lapses by it).
bool seesPhotos(const std::string& provider, const std::string& model, uint32_t nowMs);

// What a request showed of a model whose own table row does not say it takes images. In memory only (the newest eight
// models), so a restart asks again. A model whose row says so is never judged: a refusal is that photo's.
// photosAnswered: it answered a request that carried photos, so a later refusal is the photo's too.
// photosRefusedBy: it refused a request with photos and answered the same one without them. True: it is taken to see none,
// over either way to it, for kPhotoRefusalMs (the refusal may have had another cause; the next message with photos then
// asks once more); false: the refusal is the photo's.
inline constexpr uint32_t kPhotoRefusalMs = 24u * 60u * 60u * 1000u;
void photosAnswered(const std::string& provider, const std::string& model, uint32_t nowMs);
bool photosRefusedBy(const std::string& provider, const std::string& model, uint32_t nowMs);
#ifndef ARDUINO
void forgetPhotoSightForTest();   // as a restart
#endif

}  // namespace plain
}  // namespace agent

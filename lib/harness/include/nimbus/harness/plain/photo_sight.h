#pragma once
// plain/photo_sight.h - does a model take photos (lane E2-FBK1)? One answer for every place engine 2 asks: the message's
// parts, a fall-back's target and the request's own row (plain_route.cpp). Before, the message went by the provider's list
// and the request by the compiled table alone: a model only the list knows was chosen for its eyes and read "this model
// cannot see photos" in place of each one (24 Dec 2026, zai-glm-5-4 at Mistral as the backup).
#include <string>

namespace agent {
namespace plain {

// In this order: the provider's own list where it says yes or no (orch::listedImageInput); the model's own row in the
// compiled table (tools/model_caps/models.toml); the name rule (orch::headTakesImages). "cumulo": the provider and model its
// selector names, asked the same way, and where that provider's list says nothing the router's own list. A refusal of a photo is the photo's and the turn's (plain_engine.cpp photosRefused):
// it says nothing of the model.
bool seesPhotos(const std::string& provider, const std::string& model);

}  // namespace plain
}  // namespace agent

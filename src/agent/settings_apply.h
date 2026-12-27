#pragma once
// settings_apply - the device's one writer for every setting the assistant may change (lane E2-SET1). The owner's web
// page (src/net/webui.cpp) and engine 2's device.control both store a table row (nimbus/orch/settings_table.h)
// through deviceWriter(): the same store setter, the same check, the same live effect. Engine-2 images only.
#include <string>

#include "nimbus/orch/settings_table.h"

namespace agent {
namespace settings {

// The store setters of the table's rows (Writer::get reads the value in force, Writer::set stores one).
nimbus::orch::settings::Writer deviceWriter();
// The same writer for a change the assistant makes (device.control). The page shows what an ability costs beside its
// switch, so a change there counts as told; the assistant's does not: what is new still waits for its notice (E2-ABL1).
nimbus::orch::settings::Writer assistantWriter();

// The rows whose value lives in the main task's config (battery mode, the ring and attention params, the theme) or
// whose effect the main task applies (screen flip, screen rest, the low-battery light, the clock sync): defined where
// that config lives (the web surface's staged edits, drained on the main task). stageMain stores or stages `v` for
// `key` (false: not stored); mainValue reads the value to compare with (a param's override: none when not pinned), or
// with `inForce` the value in force (a param's effective value).
bool stageMain(nimbus::orch::settings::Id id, const std::string& key, int32_t v);
bool mainValue(nimbus::orch::settings::Id id, const std::string& key, int32_t& out, bool inForce);

// A You-confirm setting the owner confirmed (/budget confirm, src/agent/budget_command.cpp): `text` as the page posts
// it, read and stored by the table's rules. False when it does not read or did not store.
bool applyConfirmed(const std::string& key, const std::string& text);
// The value in force as the page posts it ("" when none is read: an action, a price).
std::string currentText(const std::string& key);

// The model pick check the page and the assistant share: "" when `model` may be `provider`'s head (`head`) or
// sub-agent model, else the sentence that names the allowed values.
std::string modelPickRefusal(const std::string& provider, bool head, const std::string& model);

}  // namespace settings
}  // namespace agent

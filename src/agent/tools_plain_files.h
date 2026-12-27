#pragma once
#include <ArduinoJson.h>

#include <functional>
#include <string>
#include <vector>

#include "nimbus/harness/plain/image_tool.h"   // image_generate, shared with the hosted Nimbus
#include "nimbus/orch/tool_registry.h"

// tools_plain_files - engine 2's files_admin and media tools over engine 1's own handlers (lane E2-P-OUT2;
// PRD section 4): pdf_write, share_file, file_stat and fetch_url (files_admin, media) and
// media_play, media_pause, media_stop (media), all behind `more`. Each maps engine 2's arguments (a store
// path, project/name) onto the engine-1 handler's ({project, name, ...}) and calls it: one copy of each
// tool for both engines. A generated image or PDF is stored and its path returned; it reaches the person
// only through `send` (lane E2-P-OUT1). fetch_url queues a download under the owner's download setting;
// /fetch approve|deny and the tg_poll pump (orchestrator_plain.cpp pollJobs) are engine 1's.
//
// The registration is portable (host-tested in test_plain_files_tools with fake handlers); the device
// binding names engine 1's handlers (files_subsystem.cpp, pdf_tool.cpp, src/sfx/music.cpp).
namespace agent::plainfiles {

// Engine 1's handlers, called with engine 1's arguments. A tool whose handler is empty is not registered.
// E2-OWN1 (B2a): a stored file as the player would take it: missing (or not the caller's to read), not audio the
// device decodes (its header sniffed: WAV or MP3), or playable at `abs`, its path on the data store.
struct StoredAudio {
  enum Kind { Missing, NotAudio, Playable } kind = Missing;
  std::string abs;
};

struct OldHandlers {
  nimbus::orch::ToolHandler stat;    // files.stat {project, name}
  nimbus::orch::ToolHandler share;   // files.share {project, name, share}
  nimbus::orch::ToolHandler fetch;   // files.fetch {url, project, name}
  nimbus::orch::ToolHandler pdf;     // files.pdf {project, name, title, text}
  nimbus::orch::ToolHandler play;    // media.play {path, queue}
  nimbus::orch::ToolHandler pause;   // media.pause {}
  nimbus::orch::ToolHandler stop;    // media.stop {}
  nimbus::orch::ToolHandler list;    // media.list {}
  std::function<bool()> pdfOpen;     // G97: pdf_write only with a card; null: ungated
  // image_generate (lane E2-ABL1): engine 2's own, over the ability table; its paid call and its store. Null: no tool.
  agent::plain::image_tool::Deps picture;
  // E2-OWN1 (B2a): media_play by a stored file's path and media_list's store files. Null: /music names only.
  std::function<StoredAudio(const std::string& project, const std::string& name, const nimbus::orch::Principal& who)>
      storedAudio;
  std::function<bool(const std::string& name)> inMusic;   // a track of the music folder
  std::function<std::vector<std::string>(const nimbus::orch::Principal& who)> audioFiles;   // "project/name"
};

// Register the engine-2 tools on `reg` over `old`. Their groups are the class table's
// (orch_tool_groups.cpp), so none is in the always-on array.
void registerTools(nimbus::orch::ToolRegistry& reg, const OldHandlers& old);

#ifdef ARDUINO
// The device: registerTools over engine 1's handlers. Called once from the engine-2 family hook
// (tools_plain.cpp registerMemoryFamilies).
void registerDevice(nimbus::orch::ToolRegistry& reg);
#endif

}  // namespace agent::plainfiles

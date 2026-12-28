#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

// chat_attach - what the web chat's Attach brings (lane E2-IN1): the name an upload is stored under, and the files that
// go with the next message. One rule for the device and a hosted Nimbus.
//
// - The page uploads a file first (/api/files/upload) and is told the name it was stored under. The name is made valid by
//   the file tools' own path rule (path_rules.h). In the chat's folder a name that exists gets a number, so an attachment
//   never replaces an older one; in any other folder an upload replaces the file of that name, as it always did.
// - The message names them in its form field `att`: "project/name", one per line. A picture goes to the head as an image,
//   like one from Telegram; any other file is one line with its path (media_label.h, MediaClass::Stored).
// Portable, Arduino-free, host-tested (test_chat_attach).
namespace nimbus::orch {

class FileStore;

inline constexpr char kChatAttachProject[] = "chat";
// The page's own name for a photo that is only on its way to one turn (a hosted Nimbus: posix_files.h isChatPhoto).
inline constexpr char kChatPhotoPrefix[] = "att-";
// The most files one message takes; the page keeps the rest for the next one. The turn's own limit (kTurnImageMax).
inline constexpr size_t kChatAttachMax = 10;
// The longest message the device's web chat takes, in bytes. A longer one is refused whole, never cut.
inline constexpr size_t kWebChatTextMax = 32768;

// The folder an upload goes to: `asked` made valid, "uploads" for none. "." and ".." stay as asked: the store refuses them.
std::string uploadProject(std::string_view asked);
// The name an upload is stored under in `project`. `taken`: whether the folder holds that name already.
std::string uploadName(std::string_view project, std::string_view asked, const std::function<bool(const std::string& name)>& taken);

struct ChatAttachment {
  std::string project, name;
  bool picture = false;   // by its name, one no model reads (HEIC) too; the bytes decide when the turn reads it
  std::string path() const { return project + "/" + name; }
  // A photo the page stored only for this turn: its Files entry goes once the turn has it.
  bool passing() const { return project == kChatAttachProject && name.rfind(kChatPhotoPrefix, 0) == 0; }
};
// The entries of `att` that name a stored file, in order, at most kChatAttachMax.
std::vector<ChatAttachment> chatAttachments(std::string_view att);

// A photo of the page (kChatPhotoPrefix) whose message never went: the name of one that is a day old, "" when there is none.
// A clock that is not set, now or when the photo came, removes nothing.
std::string unsentPhoto(const FileStore& files, uint32_t now);

// Person-facing: the refusal of a message over kWebChatTextMax. The page keeps the words in the box.
std::string webChatTooLong(size_t bytes);

}  // namespace nimbus::orch

#include "nimbus/orch/chat_attach.h"

#include <algorithm>

#include "nimbus/clock_skew.h"   // kValidEpoch
#include "nimbus/orch/file_aids.h"   // join, Num
#include "nimbus/orch/file_store.h"
#include "nimbus/orch/path_rules.h"
#include "nimbus/orch/turn_images.h"

// chat_attach - see the header (lane E2-IN1).
namespace nimbus::orch {

static_assert(kChatAttachMax == kTurnImageMax);

namespace {

// `name` with "-<n>" before its ending, within the store's limit.
std::string numbered(const std::string& name, unsigned n) {
  const size_t dot = name.rfind('.');
  const bool ending = dot != std::string::npos && dot > 0 && name.size() - dot <= kStoreExtMax;
  const std::string_view all = name, ext = ending ? all.substr(dot) : std::string_view();
  const aids::detail::Num tag(n);
  const size_t stem = std::min(all.size() - ext.size(), kStoreNameMax - ext.size() - 1 - tag.n);
  return aids::detail::join({all.substr(0, stem), "-", tag, ext});
}

// What a phone or a scanner calls a picture that no head reads: its line says so, and what to send instead.
bool otherPicture(std::string_view name) {
  const size_t dot = name.rfind('.');
  std::string ext(dot == std::string_view::npos ? std::string_view() : name.substr(dot + 1));
  for (char& c : ext)
    if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
  for (const char* e : {"heic", "heif", "avif", "tif", "tiff"})
    if (ext == e) return true;
  return false;
}

}  // namespace

std::string uploadProject(std::string_view asked) {
  if (asked == "." || asked == "..") return std::string(asked);
  const std::string p = validSegmentFor(asked, kStoreProjectMax);
  return p.empty() ? std::string("uploads") : p;
}

std::string uploadName(std::string_view project, std::string_view asked, const std::function<bool(const std::string& name)>& taken) {
  std::string name = validSegmentFor(asked, kStoreNameMax);
  if (name.empty()) name = "file";
  if (project != kChatAttachProject) return name;
  std::string out = name;
  for (unsigned n = 2; n < 10000 && taken(out); ++n) out = numbered(name, n);
  return out;
}

std::vector<ChatAttachment> chatAttachments(std::string_view att) {
  std::vector<ChatAttachment> out;
  while (!att.empty() && out.size() < kChatAttachMax) {
    const size_t nl = att.find('\n');
    const std::string_view item = att.substr(0, nl);
    att = nl == std::string_view::npos ? std::string_view() : att.substr(nl + 1);
    const size_t slash = item.find('/');
    if (slash == std::string_view::npos) continue;
    ChatAttachment a;
    a.project = std::string(item.substr(0, slash));
    a.name = std::string(item.substr(slash + 1));
    // The one traversal gate the store uses: anything else is not a file of it.
    if (!FileStore::validSegment(a.project, kStoreProjectMax) || !FileStore::validSegment(a.name, kStoreNameMax)) continue;
    a.picture = fileKindForName(a.name) == FileKind::Image || otherPicture(a.name) ||
                a.passing();
    out.push_back(std::move(a));
  }
  return out;
}

std::string unsentPhoto(const FileStore& files, uint32_t now) {
  constexpr uint32_t kSet = uint32_t(clockskew::kValidEpoch), kDay = 24 * 3600;
  for (const FileEntry* e : files.list(kChatAttachProject))
    if (e->name.rfind(kChatPhotoPrefix, 0) == 0 && e->createdAt >= kSet && now > e->createdAt && now - e->createdAt > kDay)
      return plainCopy(e->name);
  return std::string();
}

std::string webChatTooLong(size_t bytes) {
  using namespace aids::detail;
  return join({"That message is too long for the chat: ", Num((bytes + 1023) / 1024), " KB, and it takes ",
               Num(kWebChatTextMax / 1024), " KB. Shorten it, or attach it as a text file."});
}

}  // namespace nimbus::orch

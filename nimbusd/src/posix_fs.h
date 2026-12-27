#pragma once
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <cerrno>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

#include "json_size.h"
#include "nimbus/orch/episodic_log.h"

// posix_fs - the HOST/daemon backing for the portable stores.
//
// The device backs the portable EpiFs byte-file seam with an Arduino fs::FS
// (LittleFS / SD); nimbusd backs it with a plain POSIX directory tree under
// /data/mem. Nothing above the seam changes: AppendLogEpisodicStore is the same
// portable code (lib/core), so the episodic query semantics, the O(1) append,
// and the boot-scan rehydration are byte-for-byte what the device runs.
//
// Two things live here:
//   * fsutil - path/dir helpers + an atomic tmp->rename writer, the write
//     discipline every whole-file store (vectors.bin, the KV JSON, loops.json)
//     reuses so a crash mid-write never leaves a torn file the next boot loads.
//   * PosixEpiFs - EpiFs over <fstream> + <dirent.h>.
namespace nimbusd {

namespace fsutil {

// mkdir -p for `path` (a directory). Silent success if it already exists.
// Returns false only on a real error (a component is a non-directory, EACCES).
inline bool mkdirs(const std::string& path) {
  if (path.empty()) return false;
  std::string acc;
  size_t i = 0;
  if (path[0] == '/') { acc = "/"; i = 1; }
  while (i <= path.size()) {
    if (i == path.size() || path[i] == '/') {
      if (!acc.empty() && acc != "/") {
        if (mkdir(acc.c_str(), 0755) != 0 && errno != EEXIST) {
          struct stat st;
          if (stat(acc.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) return false;
        }
      }
      if (i == path.size()) break;
      acc += '/';
    } else {
      acc += path[i];
    }
    i++;
  }
  return true;
}

// The directory component of an absolute file path ("/a/b/c.txt" -> "/a/b").
inline std::string dirOf(const std::string& path) {
  const size_t slash = path.find_last_of('/');
  return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

// Read a whole file; returns false (out untouched) if it is absent/unreadable.
inline bool readFile(const std::string& path, std::string& out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  out.assign((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  return true;
}

// Write every byte (a short write is retried; EINTR is not an error).
inline bool writeAll(int fd, const std::string& bytes) {
  size_t off = 0;
  while (off < bytes.size()) {
    const ssize_t n = ::write(fd, bytes.data() + off, bytes.size() - off);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return false;
    off += (size_t)n;
  }
  return true;
}

// Make a rename inside `dir` durable. Best effort: a filesystem that refuses to
// fsync a directory still has the file's own bytes on disk.
inline void syncDir(const std::string& dir) {
  const int d = ::open(dir.empty() ? "." : dir.c_str(), O_RDONLY);
  if (d < 0) return;
  ::fsync(d);
  ::close(d);
}

// Atomic, durable whole-file write: write "<path>.tmp", fsync it, rename it over
// the target, then fsync the directory. The same discipline the device's stores
// use (tmp->rename), so a crash leaves either the previous good file or the new
// one, never a half-written or empty one (a rename that lands before its bytes do
// is exactly the empty-file-after-power-loss case, so the fsync is not optional).
inline bool writeFileAtomic(const std::string& path, const std::string& bytes, mode_t mode = 0644) {
  const std::string dir = dirOf(path);
  if (!dir.empty() && !mkdirs(dir)) return false;
  const std::string tmp = path + ".tmp";
  const int fd = ::open(tmp.c_str(), O_CREAT | O_WRONLY | O_TRUNC, mode);
  if (fd < 0) return false;
  const bool wrote = writeAll(fd, bytes) && ::fsync(fd) == 0;
  ::close(fd);
  if (!wrote || std::rename(tmp.c_str(), path.c_str()) != 0) {
    std::remove(tmp.c_str());
    return false;
  }
  syncDir(dir);
  return true;
}

}  // namespace fsutil

// PosixEpiFs - EpiFs (lib/core) over a POSIX directory tree. Paths are absolute
// ("/data/mem/episodic/2026-07-04.jsonl"); parent dirs are created on append.
class PosixEpiFs : public nimbus::orch::EpiFs {
 public:
  long append(const std::string& path, const std::string& bytes) override {
    const std::string dir = fsutil::dirOf(path);
    if (!dir.empty() && !fsutil::mkdirs(dir)) return -1;
    // The pre-append size IS this record's start offset (what the index records so
    // a later readRange pulls exactly this record back). Read it via stat, NOT
    // ofstream::tellp(): in append mode tellp() before the first write is
    // implementation-defined - correct on libc++ (macOS), but 0 on some libstdc++
    // (the daemon's Linux runtime), which would corrupt every index offset and
    // break the cold/large-history read path. The device impl uses file size too.
    // E2-MOV1: a last line a kill or a full volume cut short gets its end first. A record written on that line is
    // unreadable with it.
    const long was = size(path);
    const std::string open = was > 0 && readRange(path, was - 1, 1) != "\n" ? "\n" : "";
    std::ofstream f(path, std::ios::binary | std::ios::app);
    if (!f) return -1;
    const std::string line = open + bytes;
    f.write(line.data(), (std::streamsize)line.size());
    f.flush();
    if (!f) return -1;
    return was + (long)open.size();
  }

  std::string readAll(const std::string& path) const override {
    // A stream that meets an error in the middle ends there and says nothing: the size tells (lane E2-MOV1).
    std::string out;
    for (int i = 0; i < 2; ++i)
      if (fsutil::readFile(path, out) && (long)out.size() >= size(path)) return out;
    if (size(path) > 0) readShort_ = path.substr(path.rfind('/') + 1);
    return out;
  }
  // The last file readAll could not read to its end, "" for none.
  const std::string& readShort() const { return readShort_; }

  long size(const std::string& path) const override {
    struct stat st;
    if (stat(path.c_str(), &st) != 0) return 0;
    return (long)st.st_size;
  }

  std::string readRange(const std::string& path, long offset, long len) const override {
    const std::string got = readRangeOnce(path, offset, len);
    return got.empty() && len > 0 ? readRangeOnce(path, offset, len) : got;   // one failed read may be the moment's
  }
  static std::string readRangeOnce(const std::string& path, long offset, long len) {
    if (offset < 0 || len < 0) return std::string();
    std::ifstream f(path, std::ios::binary);
    if (!f) return std::string();
    f.seekg(0, std::ios::end);
    const long fileSize = (long)f.tellg();
    if (offset + len > fileSize) return std::string();
    f.seekg(offset, std::ios::beg);
    std::string out;
    out.resize((size_t)len);
    f.read(&out[0], (std::streamsize)len);
    if (f.gcount() != (std::streamsize)len) return std::string();
    return out;
  }

  std::vector<std::string> list(const std::string& dir) const override {
    std::vector<std::string> out;
    DIR* d = opendir(dir.c_str());
    if (!d) return out;
    for (struct dirent* e = readdir(d); e; e = readdir(d)) {
      const std::string name = e->d_name;
      if (name == "." || name == "..") continue;
      // Regular files only (no recursion, no dirs) - matches the seam contract.
      struct stat st;
      const std::string full = dir + "/" + name;
      if (stat(full.c_str(), &st) == 0 && S_ISREG(st.st_mode)) out.push_back(name);
    }
    closedir(d);
    return out;
  }

  bool remove(const std::string& path) override {
    return std::remove(path.c_str()) == 0;
  }

  bool exists(const std::string& path) const override {
    struct stat st;
    return stat(path.c_str(), &st) == 0;
  }

 private:
  mutable std::string readShort_;
};

}  // namespace nimbusd

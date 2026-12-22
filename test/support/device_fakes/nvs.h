#pragma once
// Host stand-in for the IDF's settings storage: one partition of `capacity` entries, every namespace in it. Sizes and
// the full-partition behavior follow test_nvs_full's model: a string takes one entry plus its bytes and NUL in 32-byte
// entries, a rewrite is written before the old value is erased, the same value again is no write.
#include <cstdint>
#include <cstring>
#include <map>
#include <string>

typedef int esp_err_t;
typedef uint32_t nvs_handle_t;
#define ESP_OK 0
#define ESP_ERR_NVS_NOT_FOUND 0x1102
#define ESP_ERR_NVS_NOT_ENOUGH_SPACE 0x1105
#define ESP_ERR_NVS_INVALID_STATE 0x110b
enum nvs_open_mode_t { NVS_READONLY, NVS_READWRITE };
enum nvs_type_t { NVS_TYPE_I32 = 0x14, NVS_TYPE_STR = 0x21, NVS_TYPE_BLOB = 0x42, NVS_TYPE_ANY = 0xff };
struct nvs_stats_t { size_t used_entries, free_entries, available_entries, total_entries, namespace_count; };

namespace devfake {
struct Nvs {
  struct Val { bool isInt = false; int32_t i = 0; std::string s; };
  std::map<std::string, Val> kv;
  size_t capacity = 504;
  bool open = true;      // false: the partition does not open
  static size_t entries(const Val& v) { return v.isInt ? 1 : 1 + (v.s.size() + 1 + 31) / 32; }
  size_t used() const { size_t n = 0; for (const auto& e : kv) n += entries(e.second); return n; }
  size_t available() const { return capacity > used() ? capacity - used() : 0; }
  bool put(const std::string& k, const Val& v) {
    const auto it = kv.find(k);
    if (it != kv.end() && it->second.isInt == v.isInt && it->second.i == v.i && it->second.s == v.s) return true;
    if (entries(v) > available()) return false;
    kv[k] = v;
    return true;
  }
  bool putStr(const std::string& k, const std::string& s) { Val v; v.s = s; return put(k, v); }
  bool putInt(const std::string& k, int32_t i) { Val v; v.isInt = true; v.i = i; return put(k, v); }
  // Every entry but `leave` taken by other keys.
  void fill(size_t leave) {
    for (int n = 0; available() > leave; ++n) putInt("fill" + std::to_string(n), n);
  }
};
inline Nvs& nvs() { static Nvs n; return n; }
}  // namespace devfake

inline esp_err_t nvs_open(const char*, nvs_open_mode_t, nvs_handle_t* h) {
  *h = 1;
  return devfake::nvs().open ? ESP_OK : ESP_ERR_NVS_INVALID_STATE;
}
inline void nvs_close(nvs_handle_t) {}
inline esp_err_t nvs_commit(nvs_handle_t) { return ESP_OK; }
inline esp_err_t nvs_find_key(nvs_handle_t, const char* k, nvs_type_t* t) {
  const auto it = devfake::nvs().kv.find(k);
  if (it == devfake::nvs().kv.end()) return ESP_ERR_NVS_NOT_FOUND;
  *t = it->second.isInt ? NVS_TYPE_I32 : NVS_TYPE_STR;
  return ESP_OK;
}
inline esp_err_t nvs_get_str(nvs_handle_t, const char* k, char* out, size_t* len) {
  const auto it = devfake::nvs().kv.find(k);
  if (it == devfake::nvs().kv.end() || it->second.isInt) return ESP_ERR_NVS_NOT_FOUND;
  *len = it->second.s.size() + 1;
  if (out) std::memcpy(out, it->second.s.c_str(), *len);
  return ESP_OK;
}
inline esp_err_t nvs_get_blob(nvs_handle_t, const char*, void*, size_t*) { return ESP_ERR_NVS_NOT_FOUND; }
inline esp_err_t nvs_set_str(nvs_handle_t, const char* k, const char* v) {
  return devfake::nvs().putStr(k, v) ? ESP_OK : ESP_ERR_NVS_NOT_ENOUGH_SPACE;
}
inline esp_err_t nvs_get_stats(const char*, nvs_stats_t* st) {
  const devfake::Nvs& n = devfake::nvs();
  *st = nvs_stats_t{n.used(), n.available(), n.available(), n.capacity, 1};
  return ESP_OK;
}

// Walks the stored keys in name order (nvs_entry_find to nvs_release_iterator).
#define NVS_DEFAULT_PART_NAME "nvs"
struct nvs_entry_info_t { char namespace_name[16]; char key[16]; nvs_type_t type; };
struct nvs_opaque_iterator_t { std::map<std::string, devfake::Nvs::Val>::const_iterator at; };
typedef nvs_opaque_iterator_t* nvs_iterator_t;
inline void nvs_release_iterator(nvs_iterator_t it) { delete it; }
inline esp_err_t nvs_entry_find(const char*, const char*, nvs_type_t, nvs_iterator_t* it) {
  *it = nullptr;
  if (devfake::nvs().kv.empty()) return ESP_ERR_NVS_NOT_FOUND;
  *it = new nvs_opaque_iterator_t{devfake::nvs().kv.begin()};
  return ESP_OK;
}
inline esp_err_t nvs_entry_next(nvs_iterator_t* it) {
  if (++(*it)->at != devfake::nvs().kv.end()) return ESP_OK;
  delete *it;
  *it = nullptr;
  return ESP_ERR_NVS_NOT_FOUND;
}
inline esp_err_t nvs_entry_info(nvs_iterator_t it, nvs_entry_info_t* out) {
  *out = nvs_entry_info_t{};
  std::strncpy(out->key, it->at->first.c_str(), sizeof(out->key) - 1);
  out->type = it->at->second.isInt ? NVS_TYPE_I32 : NVS_TYPE_STR;
  return ESP_OK;
}

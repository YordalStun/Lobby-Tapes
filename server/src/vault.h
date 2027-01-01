#pragma once
#include <atomic>
#include <cstdint>
#include <optional>
#include <string>
#include "gl/util.h"

namespace gl::server {

// Keeps the videos on this server's drive unreadable without the server's own key: AES-256 in counter mode, so any part of a
// file can be written or read by itself, with a key of its own for every file (made from the server's key and a random mark).
//
// What it's for: somebody who gets hold of the files, the drive or a backup. Not for somebody who controls the machine while
// the server runs: it has to be able to open videos itself, to send them and to make them smaller.
//
// The key is in media.key in the data folder. On Windows it's locked to this machine, so a copied data folder can't be opened
// anywhere else.
class Vault {
 public:
  bool open(const fs::path& data_dir, bool may_make, std::string* err);  // may_make: no video needs an older key
  bool ready() const { return !key_.empty(); }
  static std::string new_mark();                                         // for one file; kept with it in the database
  // Locks or unlocks (it's the same) a piece of a file that starts at `offset`. An empty mark: the file isn't locked.
  bool turn(const std::string& mark, int64_t offset, char* data, size_t n) const;
  // A whole file, locked under `to` / unlocked from `from`.
  bool copy(const fs::path& in, const std::string& from, const fs::path& out, const std::string& to, const std::atomic<bool>* run = nullptr) const;

 private:
  std::string key_;
};

}  // namespace gl::server

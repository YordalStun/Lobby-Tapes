#include "vault.h"
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <fstream>
#include <memory>
#include "crypto.h"
#include "gl/log.h"
#ifdef _WIN32
#include <windows.h>
#include <wincrypt.h>
#endif

namespace gl::server {
namespace {
constexpr const char* kFile = "media.key";

#ifdef _WIN32
std::optional<std::string> machine_lock(const std::string& in, bool lock) {
  DATA_BLOB a{static_cast<DWORD>(in.size()), reinterpret_cast<BYTE*>(const_cast<char*>(in.data()))}, b{};
  const BOOL ok = lock ? CryptProtectData(&a, L"Lobby Tapes server", nullptr, nullptr, nullptr, CRYPTPROTECT_LOCAL_MACHINE | CRYPTPROTECT_UI_FORBIDDEN, &b)
                       : CryptUnprotectData(&a, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &b);
  if (!ok) return std::nullopt;
  std::string out(reinterpret_cast<char*>(b.pbData), b.cbData);
  LocalFree(b.pbData);
  return out;
}
#endif
}  // namespace

bool Vault::open(const fs::path& dir, bool may_make, std::string* err) {
  const fs::path file = dir / kFile;
  auto fail = [&](const std::string& m) { if (err) *err = m; return false; };
  std::error_code ec;
  if (fs::exists(file, ec)) {
    const auto text = read_file(file);
    if (!text) return fail("couldn't read " + file.string());
    const std::string t = trim(*text);
    const auto at = t.find(':');
    auto raw = at == std::string::npos ? std::nullopt : crypto::unbase64(t.substr(at + 1));
    if (!raw) return fail(file.string() + " is damaged, so the videos here can't be opened. Put it back from a backup, or start once with --new-media-key to go on without them");
    if (t.starts_with("machine:")) {
#ifdef _WIN32
      raw = machine_lock(*raw, false);
#else
      raw.reset();
#endif
    }
    if (!raw || raw->size() != 32) return fail("the videos here were locked on another machine and can't be opened on this one. Start once with --new-media-key to go on without them: people and crews stay");
    key_ = *raw;
    return true;
  }
  if (!may_make) return fail(file.string() + " is gone, so the videos here can't be opened. Put it back from a backup, or start once with --new-media-key to go on without them");
  const std::string key = crypto::random_bytes(32);
  std::string text = "key:" + crypto::base64(key);
#ifdef _WIN32
  if (auto locked = machine_lock(key, true)) text = "machine:" + crypto::base64(*locked);
#endif
  if (!atomic_write(file, text + "\n")) return fail("couldn't write " + file.string());
#ifndef _WIN32
  fs::permissions(file, fs::perms::owner_read | fs::perms::owner_write, ec);
#endif
  key_ = key;
  log_info("made the key that locks videos on this drive");
  return true;
}

std::string Vault::new_mark() { return crypto::random_token(16); }

bool Vault::turn(const std::string& mark, int64_t offset, char* data, size_t n) const {
  if (mark.empty() || !n) return true;
  if (key_.empty() || offset < 0) return false;
  unsigned char own[32];
  unsigned int len = 0;
  if (!HMAC(EVP_sha256(), key_.data(), static_cast<int>(key_.size()), reinterpret_cast<const unsigned char*>(mark.data()), mark.size(), own, &len) || len != 32) return false;
  // The key belongs to this file alone, so the counter can simply be the place in the file.
  unsigned char iv[16] = {};
  for (uint64_t block = static_cast<uint64_t>(offset) / 16, i = 15; i >= 8; --i, block >>= 8) iv[i] = static_cast<unsigned char>(block);
  std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> c(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
  bool ok = c && EVP_EncryptInit_ex(c.get(), EVP_aes_256_ctr(), nullptr, own, iv) == 1;
  int got = 0;
  if (const int skip = static_cast<int>(offset % 16); ok && skip) {
    unsigned char none[16] = {};
    ok = EVP_EncryptUpdate(c.get(), none, &got, none, skip) == 1;
  }
  auto* p = reinterpret_cast<unsigned char*>(data);
  while (ok && n) {
    const int part = static_cast<int>(std::min<size_t>(n, 1 << 20));
    ok = EVP_EncryptUpdate(c.get(), p, &got, p, part) == 1 && got == part;
    p += part;
    n -= static_cast<size_t>(part);
  }
  OPENSSL_cleanse(own, sizeof own);
  return ok;
}

bool Vault::copy(const fs::path& in, const std::string& from, const fs::path& out, const std::string& to, const std::atomic<bool>* run) const {
  std::ifstream i(in, std::ios::binary);
  std::ofstream o(out, std::ios::binary | std::ios::trunc);
  std::string buf(1 << 20, '\0');
  int64_t at = 0;
  while (i && o && (!run || *run)) {
    i.read(buf.data(), static_cast<std::streamsize>(buf.size()));
    const auto n = i.gcount();
    if (n <= 0) break;
    if (!turn(from, at, buf.data(), static_cast<size_t>(n)) || !turn(to, at, buf.data(), static_cast<size_t>(n))) return false;
    o.write(buf.data(), n);
    at += n;
  }
  const bool whole = i.eof() && (!run || *run);
  o.close();
  return whole && !o.fail();
}

}  // namespace gl::server

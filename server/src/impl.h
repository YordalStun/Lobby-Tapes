#pragma once
// Private to the server's own source files.
#ifndef CPPHTTPLIB_OPENSSL_SUPPORT
#define CPPHTTPLIB_OPENSSL_SUPPORT
#endif
#include <httplib/httplib.h>
#include <atomic>
#include <condition_variable>
#include <map>
#include <mutex>
#include <set>
#include "db.h"
#include "encoder.h"
#include "gl/invite.h"
#include "gl/lan.h"
#include "lan.h"
#include "server.h"
#include "gate.h"
#include "throttle.h"
#include "transfers.h"
#include "updater.h"
#include "vault.h"

namespace gl::server {
using nlohmann::json;
using db::Stmt;

struct FriendServer::Caller {
  int64_t user_id = 0;
  std::string username;
  std::string name;  // what the crew sees
  std::string role;
  int64_t group_id = 0;
  std::string fingerprint;
  bool admin = false;
};

struct FriendServer::Impl {
  std::unique_ptr<db::Db> db;
  std::unique_ptr<httplib::SSLServer> http;
  crypto::KeyCert ca;
  std::string ca_tag;      // the fingerprint part of an invite
  std::string server_url;  // from setup
  std::mutex maint_mu;
  std::condition_variable maint_cv;
  std::mutex set_mu;
  RunSettings set;
  std::atomic<int64_t> rev{0};
  int64_t started_ms = 0;
  Throttle in, out;
  Transfers transfers;
  std::mutex busy_mu;
  std::set<std::string> busy;  // uploads being written right now
  std::unique_ptr<Encoder> encoder;
  std::unique_ptr<Updater> updater;
  std::mutex lan_mu;  // switching it on and off, one at a time
  std::unique_ptr<Gate> gate;
  LanDoor lan;
  // Someone who's in already, on a PC that isn't yet: right password, waiting for a yes on a PC that is. In memory: a restart
  // of the server only means asking again.
  struct Arrival { std::string id, username, crew, pc, check; int64_t user_id = 0, at = 0; bool yes = false, no = false; };
  std::mutex arrive_mu;
  std::map<std::string, Arrival> arrivals;  // by the hash of the ticket that PC holds
  struct Link { std::string over; int64_t mbps = 0; };
  Vault vault;
  // Who started crews here lately, and who tried: by address, in memory.
  struct Starts { std::vector<int64_t> made, tried; };
  std::mutex start_mu;
  std::map<std::string, Starts> starts;
  std::unique_ptr<httplib::Server> panel;
  std::thread panel_thread;
  std::string panel_key;
  int panel_port = 0;
  std::map<int64_t, Link> links;  // user -> how their PC reaches this server in LAN Mode; behind the database's lock
};

inline int64_t now_ms() { return unix_ms(); }
constexpr int64_t kArrivalMs = 15 * 60'000;  // how long a new PC can wait for its yes

inline void reply(httplib::Response& res, int status, const json& body) {
  res.status = status;
  // Text people typed can hold broken characters; never fail over one.
  res.set_content(body.dump(-1, ' ', false, json::error_handler_t::replace), "application/json");
}
inline void error(httplib::Response& res, int status, const std::string& msg, const char* why = nullptr) {
  json b = {{"error", msg}};
  if (why) b["why"] = why;
  reply(res, status, b);
}
// The request's JSON object; anything else counts as missing.
inline std::optional<json> body_json(const httplib::Request& req) {
  auto j = json::parse(req.body, nullptr, false);
  if (j.is_discarded() || !j.is_object()) return std::nullopt;
  return j;
}
// Reads that don't throw when a field has the wrong type.
inline std::string text(const json& j, const char* k, size_t max = 400) {
  auto it = j.find(k);
  return it != j.end() && it->is_string() ? it->get<std::string>().substr(0, max) : std::string{};
}
inline int64_t whole(const json& j, const char* k, int64_t def = 0) {
  auto it = j.find(k);
  return it != j.end() && it->is_number() ? it->get<int64_t>() : def;
}
inline bool yes(const json& j, const char* k, bool def = false) {
  auto it = j.find(k);
  return it != j.end() && it->is_boolean() ? it->get<bool>() : def;
}
// On a server for everyone people have no user name or password, only their PC's certificate. This stands for them instead.
inline std::string nobody_id() { return "u-" + crypto::random_token(10); }
// Where a request comes from is on this network (or this PC).
inline bool from_nearby(const httplib::Request& req) { return is_private_host(plain_ip(req.remote_addr)); }
inline std::string size_text(int64_t b) { return format_bytes(static_cast<uint64_t>(std::max<int64_t>(0, b))); }

}  // namespace gl::server

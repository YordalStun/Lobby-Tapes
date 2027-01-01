#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>
#include <nlohmann/json.hpp>
#include "crypto.h"
#include "gl/invite.h"
#include "gl/util.h"
#include "settings.h"

namespace httplib { class SSLServer; struct Request; struct Response; }

namespace gl::server {

constexpr int64_t GB = 1024LL * 1024 * 1024;

// Sized for the decided target: one group of 5 friends on a 100 GB VPS. The
// owner can change the ones that matter in Admin (RunSettings).
struct Options {
  fs::path data_dir;
  std::string bind = "::";  // dual stack; "0.0.0.0" for IPv4 only
  int port = 8443;                         // 0 = pick a free port (tests)
  int pbkdf2_iterations = 210000;
  int64_t media_cap_bytes = 55 * GB;
  int64_t full_reserve_bytes = 10 * GB;    // full-quality clips; the rest is for multi-cam copies
  int64_t default_weekly_cap = 9 * GB;
  int max_members = 5;
  int retention_days = 7;
  int64_t max_chunk_bytes = 16LL * 1024 * 1024;
  int64_t lan_keep_free = 2 * GB;          // LAN Mode fills the disk up to here
  int session_hours = 24;
  bool gate_local_too = false;             // tests: the gate counts their own network too
  fs::path program_home;                   // where updates of the server go (versions.h); empty = it doesn't update
  int panel_port = 0;                      // 0 = the one after `port`
  bool new_media_key = false;              // go on without the videos that can't be opened any more
  int build = 0;                           // the build that's running; 0 = this_build()
  int presence_fresh_ms = 90'000;          // the app reports every 30 s
};

struct InitResult {
  std::string server_url;
};

struct NewUser {
  std::string username;
  std::string temp_password;
  std::string setup_json;           // contents of <username>.gl-cert
  crypto::KeyCert device;           // also returned for tests and tooling
  std::string fingerprint;
};

class FriendServer {
 public:
  explicit FriendServer(Options o);
  ~FriendServer();

  // First-time setup: certificate authority and server certificate.
  static std::optional<InitResult> init(const fs::path& data_dir, const std::vector<std::string>& hosts,
                                        int port, std::string* err);
  static bool is_set_up(const fs::path& data_dir);
  bool open(std::string* err);  // load database and certificates

  // Things the console and the owner's Admin pages share. `who` goes in the log.
  std::optional<std::string> create_group(const std::string& name, std::string* err, const std::string& who = "console");  // -> invite code
  std::optional<NewUser> add_user(const std::string& username, const std::string& group, const std::string& role,
                                  int64_t weekly_cap_bytes, std::string* err, const std::string& who = "console");
  std::optional<NewUser> issue_device(const std::string& username, std::string* err, const std::string& who = "console");
  std::optional<std::string> reset_password(const std::string& username, std::string* err, const std::string& who = "console");
  bool set_weekly_cap(const std::string& username, int64_t bytes, std::string* err, const std::string& who = "console");
  bool set_display_name(const std::string& username, const std::string& name, std::string* err, const std::string& who = "console");
  bool remove_user(const std::string& username, std::string* err, const std::string& who = "console");
  bool revoke_device(const std::string& fingerprint, std::string* err, const std::string& who = "console");
  bool make_owner(const std::string& username, std::string* err);

  // A crew of its own, from someone nobody knows (only on a server for everyone). `why`: as in /join.
  std::optional<NewUser> start_crew(const std::string& crew, const std::string& name, std::string* why, std::string* err);
  bool set_crew(int64_t id, const nlohmann::json& j, std::string* err, const std::string& who);  // name, space_gb, places, blocked, encode
  bool remove_crew(int64_t id, std::string* err, const std::string& who);
  int clear_crew(int64_t id, const std::string& who);  // its videos; how many
  std::string cloud_line();                            // what the app needs to find this server: HOST:PORT/TAG

  // The server's own panel: a page on this machine only (panel.cpp).
  std::string panel_link();                            // with its key; empty if it isn't on
  nlohmann::json panel_state();                        // crews and their room; nothing about the people in them

  // One-line invites (see gl/invite.h).
  bool has_owner();
  std::optional<std::string> setup_line(std::string* err);  // for the first owner; a new code each time, good for a day
  std::optional<std::string> device_line(const std::string& username, std::string* err, const std::string& who = "console");  // lets NAME sign in on a new PC
  std::string invite_line(const std::string& code);         // for a crew's invite code
  std::vector<std::pair<std::string, std::string>> invite_lines();  // every crew: name, line

  nlohmann::json status();
  nlohmann::json list_users();
  void maintenance();  // retention, caps, expired tokens
  nlohmann::json encoder_test();  // measure this machine now (console)

  // HTTPS
  bool start(std::string* err);  // listens on a background thread
  void stop();
  int port() const { return port_; }
  bool next_version() const { return next_version_; }  // a newer version is waiting: stop and end with kNextVersion

  const Options& options() const { return opt_; }
  RunSettings settings();
  bool change_settings(const nlohmann::json& j, std::string* err, const std::string& who = "console");
  fs::path ca_path() const { return opt_.data_dir / "ca.pem"; }

 private:
  struct Caller;
  void routes();        // everything a signed-in friend can do
  void join_routes();   // the only calls open to a PC without a certificate
  void admin_routes();  // the owner's Admin pages
  void crew_routes();   // what a crew's own leader can do, and leaving (crews.cpp)
  CrewRules crew_rules(int64_t group_id);
  int places(const CrewRules& r);                 // how many people fit
  int64_t crew_space(const CrewRules& r);         // 0 = no limit of its own
  int64_t crew_used(int64_t group_id);            // what's there and what has been promised
  // Makes room in the crew's own space, oldest first. False: there's no way this fits.
  bool make_crew_room(int64_t group_id, int64_t bytes);
  int64_t new_member_cap();
  void settle_crew(int64_t group_id);             // somebody left: a new leader, or the crew is over
  std::optional<Caller> auth(const httplib::Request& req, httplib::Response& res, bool admin);
  std::string peer_fingerprint(const httplib::Request& req);
  int64_t stored_bytes(const std::string& where_sql, const std::vector<std::string>& args = {});
  void delete_upload(const std::string& id, const std::string& why);
  bool open_vault(std::string* err);
  void audit(const std::string& who, const std::string& what);
  bool locked_out(const std::string& source);
  void note_failure(const std::string& source);
  void clear_failures(const std::string& source);
  fs::path media_path(const std::string& upload_id) const;
  std::string address();  // host[:port] friends connect to
  std::string new_code(const std::string& kind, int64_t user_id, int64_t valid_ms);
  int64_t caps_total(const std::string& except_user = {});
  bool name_taken(int64_t group_id, const std::string& name, int64_t except_user);
  void changed();  // something the crew can see changed: their apps refresh
  void start_panel();
  void stop_panel();
  void start_encoder();
  void start_updater();
  void apply_lan_mode();  // listens for the crew's PCs while LAN Mode is on
  // This request comes from an app that found the server on its own network while LAN Mode is on.
  bool on_lan(const httplib::Request& req, const nlohmann::json& body);
  void count_traffic();

  Options opt_;
  struct Impl;
  std::unique_ptr<Impl> impl_;
  int port_ = 0;
  std::thread thread_;
  std::thread maint_;
  std::atomic<bool> running_{false}, next_version_{false};
};

}  // namespace gl::server

// The join door: the only thing a PC without a certificate can reach.
//
//   GET  /join/hello    the server's certificate authority and build. Nothing private:
//                       the app checks the fingerprint in its invite against it before
//                       it sends anything of its own.
//   POST /join/lookup   {code} -> what the code is for
//   POST /join          {code, ...} -> this PC's own certificate, as in a setup file
//   POST /join/again    {code, username, password} -> a ticket: someone who's in already, on a new PC.
//                       The invite and a password aren't enough: a PC of theirs that's in has to say yes
//   POST /join/wait     {ticket} -> still waiting, no, or this PC's certificate
//
// Wrong codes and passwords count towards the same lockout as wrong sign-ins.
#include "impl.h"
#include "gl/log.h"
#include "gl/version.h"

namespace gl::server {

namespace {
constexpr size_t kMaxJoinBody = 64 * 1024;
constexpr const char* kWrongCode = "that code doesn't work. Check it, or ask for a new one";
constexpr const char* kLocked = "too many wrong tries. Wait 15 minutes and try again";
}  // namespace

void FriendServer::join_routes() {
  auto& http = *impl_->http;
  auto& d = *impl_->db;

  // Runs before any of a request's body is read.
  http.set_pre_routing_handler([this](const httplib::Request& req, httplib::Response& res) {
    using H = httplib::Server::HandlerResponse;
    const bool join = req.path == "/join" || req.path == "/join/lookup" || req.path == "/join/hello" || req.path == "/join/again" || req.path == "/join/crew" || req.path == "/join/wait";
    if (join) {
      const auto len = req.get_header_value_u64("Content-Length");
      if (req.method == "GET" || (req.method == "POST" && req.has_header("Content-Length") && !req.has_header("Transfer-Encoding") && len <= kMaxJoinBody)) return H::Unhandled;
      res.set_header("Connection", "close");
      error(res, 413, "bad request");
      return H::Handled;
    }
    if (peer_fingerprint(req).empty()) {
      res.set_header("Connection", "close");
      error(res, 401, "this PC isn't part of the crew yet", "no_certificate");
      return H::Handled;
    }
    // Only parts of videos are large.
    if (req.method != "PUT" && req.get_header_value_u64("Content-Length") > 2 * 1024 * 1024) {
      res.set_header("Connection", "close");
      error(res, 413, "bad request");
      return H::Handled;
    }
    return H::Unhandled;
  });

  http.Get("/join/hello", [this](const httplib::Request&, httplib::Response& res) {
    reply(res, 200, {{"ca_pem", impl_->ca.cert_pem}, {"server", build_to_json(this_build())}, {"open_crews", settings().cloud && settings().open_crews}, {"cloud", settings().cloud},
                     {"places", settings().max_members}, {"retention_days", settings().retention_days}, {"crew_space_gb", settings().crew_space / GB}});
  });

  struct Found { std::string kind; int64_t user_id = 0, group_id = 0; std::string group; };
  // What a code opens: a crew's invite, the first owner's setup, or a new PC for someone.
  auto find = [this, &d](const std::string& raw) -> std::optional<Found> {
    const std::string code = tidy_code(raw);
    if (code.empty()) return std::nullopt;
    std::lock_guard lk(d.mutex());
    Stmt g(d.raw(), "SELECT id,name FROM groups WHERE invite_code=?");
    g.bind(1, code);
    if (g.step()) return Found{"crew", 0, g.i64(0), g.str(1)};
    Stmt c(d.raw(), "SELECT c.kind,COALESCE(c.user_id,0),COALESCE(g.id,0),COALESCE(g.name,'') FROM codes c LEFT JOIN users u ON u.id=c.user_id "
                    "LEFT JOIN groups g ON g.id=u.group_id WHERE c.code_hash=? AND c.expires_ms>?");
    c.bind(1, crypto::sha256_hex(code)).bind(2, now_ms());
    if (!c.step()) return std::nullopt;
    if (c.str(0) == "setup" && (has_owner() || settings().cloud)) return std::nullopt;
    return Found{c.str(0), c.i64(1), c.i64(2), c.str(3)};
  };
  auto seats_left = [this, &d](int64_t gid) -> int64_t {
    const auto set = settings();
    std::lock_guard lk(d.mutex());
    Stmt n(d.raw(), "SELECT COUNT(*) FROM users WHERE group_id=?");
    n.bind(1, gid);
    n.step();
    const auto rules = crew_rules(gid);
    if (rules.blocked) return 0;
    const int64_t by_seat = places(rules) - n.i64(0);
    if (set.cloud) return std::max<int64_t>(0, by_seat);  // the crew's space is shared, however many there are
    const int64_t room = set.multicam_share() - caps_total();
    // A smaller share than usual is still worth joining for, down to 1 GB.
    const int64_t by_room = room < std::min<int64_t>(GB, set.member_cap) ? 0 : std::max<int64_t>(1, room / std::max<int64_t>(1, set.member_cap));
    return std::max<int64_t>(0, std::min(by_seat, by_room));
  };

  http.Post("/join/lookup", [this, &d, find, seats_left](const httplib::Request& req, httplib::Response& res) {
    const std::string src = "join:" + req.remote_addr;
    if (locked_out(src)) return error(res, 429, kLocked, "locked");
    auto b = body_json(req);
    auto f = b ? find(text(*b, "code", 40)) : std::nullopt;
    if (!f) { note_failure(src); return error(res, 404, kWrongCode, "wrong_code"); }
    const bool file = f->kind == "export";  // what somebody took along from their other PC
    json out = {{"kind", file ? "device" : f->kind}, {"pin", file && settings().cloud}, {"certificate_only", settings().cloud}, {"server", build_to_json(this_build())}};
    std::lock_guard lk(d.mutex());
    if (f->kind == "crew") {
      json names = json::array();
      Stmt s(d.raw(), "SELECT display_name FROM users WHERE group_id=? ORDER BY id");
      s.bind(1, f->group_id);
      while (s.step()) names.push_back(s.str(0));
      out["crew"] = f->group;
      out["members"] = names;
      out["seats_left"] = seats_left(f->group_id);
    } else if (f->kind == "device" || file) {
      Stmt s(d.raw(), "SELECT username,display_name FROM users WHERE id=?");
      s.bind(1, f->user_id);
      if (!s.step()) return error(res, 404, kWrongCode, "wrong_code");
      out["crew"] = f->group;
      out["username"] = s.str(0);
      out["name"] = s.str(1);
    } else {
      Stmt s(d.raw(), "SELECT name FROM groups ORDER BY id LIMIT 1");
      out["crew"] = s.step() ? s.str(0) : "";  // only a server set up on the console has one already
    }
    reply(res, 200, out);
  });

  // The same person on another PC, with the crew's own invite.
  http.Post("/join/again", [this, &d, find](const httplib::Request& req, httplib::Response& res) {
    const std::string src = "join:" + req.remote_addr;
    if (locked_out(src)) return error(res, 429, kLocked, "locked");
    auto b = body_json(req);
    auto f = b ? find(text(*b, "code", 40)) : std::nullopt;
    if (settings().cloud) return error(res, 409, "there are no passwords here. On a PC that's in, open Crew, You, Add another PC, and paste that line here", "certificate_only");
    if (!f || f->kind != "crew") { note_failure(src); return error(res, 404, kWrongCode, "wrong_code"); }
    const std::string who = trim(text(*b, "username", 80));
    Impl::Arrival a;
    std::string hash;
    {
      std::lock_guard lk(d.mutex());
      // The user name, or else the name the crew sees: the first setup makes user names by itself.
      for (const char* by : {"username=?", "display_name=? COLLATE NOCASE"}) {
        Stmt s(d.raw(), std::string("SELECT id,username,pass_hash FROM users WHERE group_id=? AND ") + by);
        s.bind(1, f->group_id).bind(2, who);
        if (s.step()) { a.user_id = s.i64(0); a.username = s.str(1); hash = s.str(2); break; }
      }
    }
    // Nobody by that name takes as long and sounds the same as a wrong password.
    static const std::string nobody = crypto::hash_password(crypto::random_token(), opt_.pbkdf2_iterations);
    const bool right = crypto::verify_password(text(*b, "password", 1000), hash.empty() ? nobody : hash);
    if (!right || hash.empty()) { note_failure(src); return error(res, 401, "that user name or password is wrong", "wrong_password"); }
    // Its failures stay counted: that password may be a lucky guess, only the yes says it's them.
    const std::string ticket = crypto::random_token();
    a.id = crypto::random_token(8);
    a.crew = f->group;
    a.pc = trim(text(*b, "pc", 60));
    a.check = crypto::random_code(4, "0123456789");
    a.at = now_ms();
    {
      std::lock_guard lk(impl_->arrive_mu);
      std::erase_if(impl_->arrivals, [&](auto& x) { return x.second.user_id == a.user_id || a.at - x.second.at > kArrivalMs; });
      impl_->arrivals[crypto::sha256_hex(ticket)] = a;
    }
    audit(a.username, "signed in on a new PC, which waits for a yes on one of theirs");
    changed();
    reply(res, 202, {{"ticket", ticket}, {"check", a.check}, {"username", a.username}, {"minutes", kArrivalMs / 60'000}});
  });

  http.Post("/join/wait", [this](const httplib::Request& req, httplib::Response& res) {
    auto b = body_json(req);
    Impl::Arrival a;
    {
      std::lock_guard lk(impl_->arrive_mu);
      auto it = b ? impl_->arrivals.find(crypto::sha256_hex(text(*b, "ticket", 100))) : impl_->arrivals.end();
      if (it == impl_->arrivals.end() || now_ms() - it->second.at > kArrivalMs) return error(res, 404, "nobody said yes in time. Sign in again", "too_late");
      a = it->second;
      if (!a.yes && !a.no) return reply(res, 200, {{"waiting", true}});
      impl_->arrivals.erase(it);  // it works once
    }
    if (a.no) return error(res, 403, "your other PC said no", "said_no");
    std::string err;
    auto nu = issue_device(a.username, &err, a.username);
    if (!nu) return error(res, 500, err);
    clear_failures("join:" + req.remote_addr);
    changed();
    reply(res, 201, {{"username", a.username}, {"crew", a.crew}, {"setup_file", json::parse(nu->setup_json)}});
  });

  // A crew of your own, on a server for everyone.
  http.Post("/join/crew", [this](const httplib::Request& req, httplib::Response& res) {
    const std::string src = "join:" + req.remote_addr, ip = Gate::address(plain_ip(req.remote_addr));
    if (const auto set = settings(); !set.cloud || !set.open_crews) return error(res, 403, set.cloud ? "no new crews can be started right now" : "this server only takes people with an invite", "closed");
    if (locked_out(src)) return error(res, 429, kLocked, "locked");
    auto recent = [&](std::vector<int64_t>& v, int64_t ms) { std::erase_if(v, [&](int64_t t) { return t < now_ms() - ms; }); return v.size(); };
    {
      std::lock_guard lk(impl_->start_mu);
      if (impl_->starts.size() > 20'000) impl_->starts.clear();  // somebody with a lot of addresses; the day's limit still holds
      auto& s = impl_->starts[ip];
      if (recent(s.made, 24 * 3600'000LL) >= 3) return error(res, 429, "a few crews were started from here today already. Try again tomorrow", "too_many");
      if (recent(s.tried, 3600'000LL) >= 20) return error(res, 429, "too many tries. Wait an hour and try again", "too_many");
      s.tried.push_back(now_ms());
    }
    auto b = body_json(req);
    if (!b) return error(res, 400, "bad request");
    std::string why, err;
    auto nu = start_crew(text(*b, "crew_name", 80), text(*b, "display_name", 200), &why, &err);
    if (!nu) return error(res, why == "full" || why == "too_many" ? 429 : why.ends_with("_taken") ? 409 : 400, err, why.c_str());
    {
      std::lock_guard lk(impl_->start_mu);
      impl_->starts[ip].made.push_back(now_ms());
    }
    clear_failures(src);
    changed();
    reply(res, 201, {{"username", nu->username}, {"crew", trim(text(*b, "crew_name", 80))}, {"owner", true}, {"certificate_only", true}, {"setup_file", json::parse(nu->setup_json)}});
  });

  http.Post("/join", [this, &d, find, seats_left](const httplib::Request& req, httplib::Response& res) {
    const std::string src = "join:" + req.remote_addr;
    if (locked_out(src)) return error(res, 429, kLocked, "locked");
    auto b = body_json(req);
    auto f = b ? find(text(*b, "code", 40)) : std::nullopt;
    if (!f) { note_failure(src); return error(res, 404, kWrongCode, "wrong_code"); }
    const bool only_cert = settings().cloud;
    const std::string password = text(*b, "password", 1000);
    std::string err;

    if (f->kind == "device" || f->kind == "export") {
      const bool file = f->kind == "export";
      const std::string id = crypto::sha256_hex(tidy_code(text(*b, "code", 40)));
      std::string user, hash;
      {
        std::lock_guard lk(d.mutex());
        Stmt s(d.raw(), "SELECT username,pass_hash FROM users WHERE id=?");
        s.bind(1, f->user_id);
        if (!s.step()) return error(res, 404, kWrongCode, "wrong_code");
        user = s.str(0);
        hash = s.str(1);
      }
      if (file && only_cert) {
        // Five wrong PINs in a row and the file is no good any more: whoever found it can't try them all. Counted before it's
        // looked at, so trying many at once doesn't help either.
        if (d.run("UPDATE codes SET tries=tries+1 WHERE code_hash=? AND tries<5", {id}) == 0) {
          d.run("DELETE FROM codes WHERE code_hash=?", {id});
          return error(res, 404, "that file has stopped working after too many wrong PINs. Save a new one on your other PC", "file_dead");
        }
        {
          std::lock_guard lk(d.mutex());
          Stmt s(d.raw(), "SELECT pin FROM codes WHERE code_hash=?");
          s.bind(1, id);
          hash = s.step() ? s.str(0) : "";
        }
        if (hash.empty() || !crypto::verify_password(password, hash)) { note_failure(src); return error(res, 401, "that PIN is wrong", "wrong_password"); }
        d.run("UPDATE codes SET tries=0 WHERE code_hash=?", {id});
      }
      if (!only_cert && !crypto::verify_password(password, hash)) { note_failure(src); return error(res, 401, "that password is wrong", "wrong_password"); }
      if (!file && d.run("DELETE FROM codes WHERE code_hash=?", {id}) == 0)
        return error(res, 404, kWrongCode, "wrong_code");  // used a moment ago
      auto nu = issue_device(user, &err, user);
      if (!nu) return error(res, 500, err);
      clear_failures(src);
      return reply(res, 201, {{"username", user}, {"crew", f->group}, {"certificate_only", only_cert}, {"setup_file", json::parse(nu->setup_json)}});
    }

    const std::string username = only_cert ? nobody_id() : trim(text(*b, "username", 80));  // whatever an older app sent isn't kept
    if (!valid_username(username)) return error(res, 400, "user names are 2 to 32 letters, numbers, dots or dashes, without spaces", "bad_username");
    const std::string shown = text(*b, "display_name", 200);
    const std::string name = tidy_display_name(shown.empty() && !only_cert ? username : shown, &err);
    if (name.empty()) return error(res, 400, err, "bad_name");
    if (!only_cert && password.size() < 8) return error(res, 400, "use a password of at least 8 characters", "short_password");
    const std::string hash = only_cert ? "" : crypto::hash_password(password, opt_.pbkdf2_iterations);  // slow on purpose: outside the lock

    std::string group = f->group;
    const bool owner = f->kind == "setup";
    {
      std::lock_guard lk(d.mutex());
      Stmt u(d.raw(), "SELECT 1 FROM users WHERE username=?");
      u.bind(1, username);
      if (u.step()) return error(res, 409, "someone already uses that user name. Pick another", "username_taken");
      int64_t gid = f->group_id;
      if (owner) {
        if (has_owner()) return error(res, 404, kWrongCode, "wrong_code");
        Stmt g(d.raw(), "SELECT id,name FROM groups ORDER BY id LIMIT 1");
        if (g.step()) { gid = g.i64(0); group = g.str(1); }
        else {
          group = trim(text(*b, "crew_name", 80));
          if (!create_group(group, &err, username)) return error(res, 400, err, "bad_crew_name");
          Stmt n(d.raw(), "SELECT id FROM groups WHERE name=?");
          n.bind(1, group);
          n.step();
          gid = n.i64(0);
        }
      }
      if (seats_left(gid) <= 0) return error(res, 409, "this crew is full. Ask the owner to make room", "crew_full");
      if (name_taken(gid, name, 0)) return error(res, 409, "someone in the crew already uses that name. Pick another", "name_taken");
      const int64_t cap = new_member_cap();
      d.run("INSERT INTO users(username,display_name,pass_hash,role,is_admin,group_id,weekly_cap_bytes,must_change_password,created_ms) VALUES(?,?,?,?,?,?,?,0,?)",
            {username, name, hash, std::string(owner ? "owner" : "member"), static_cast<int64_t>(owner), gid, cap, now_ms()});
      if (owner) {
        d.run("UPDATE groups SET owner_id=? WHERE id=?", {d.last_id(), gid});
        d.run("DELETE FROM codes WHERE kind='setup'");
      }
    }
    audit(username, owner ? "set up this server as its owner" : "joined " + group + " as " + name);
    auto nu = issue_device(username, &err, username);
    if (!nu) return error(res, 500, err);
    clear_failures(src);
    changed();
    reply(res, 201, {{"username", username}, {"crew", group}, {"owner", owner}, {"certificate_only", only_cert}, {"setup_file", json::parse(nu->setup_json)}});
  });
}

}  // namespace gl::server

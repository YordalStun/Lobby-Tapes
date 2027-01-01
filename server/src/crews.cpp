// Crews as things of their own: how much room each has, who leads it, and starting one on a server for everyone.
//
//   POST /api/crew/invite                     a new invite; the old line stops working
//   POST /api/crew/members/NAME/remove        out of the crew, with the videos they shared
//   POST /api/crew/members/NAME/password      a one-time password
//   POST /api/crew/members/NAME/new-pc        a line for a new PC of theirs
//   POST /api/leave        {password}         (no password on a server for everyone) your account and everything you shared are gone
//
// Only for the crew's own leader, about people in that crew. The server's owner has the Admin pages and the panel instead.
#include "impl.h"
#include "gl/log.h"
#include "gl/version.h"

namespace gl::server {

CrewRules FriendServer::crew_rules(int64_t gid) {
  CrewRules r;
  auto& d = *impl_->db;
  std::lock_guard lk(d.mutex());
  Stmt s(d.raw(), "SELECT space_bytes,places,blocked,encode FROM groups WHERE id=?");
  s.bind(1, gid);
  if (!s.step()) return r;
  r.space = s.i64(0);
  r.places = static_cast<int>(s.i64(1));
  r.blocked = s.i64(2) != 0;
  r.read_encode(s.str(3));
  return r;
}
int FriendServer::places(const CrewRules& r) { return r.places > 0 ? r.places : settings().max_members; }
int64_t FriendServer::crew_space(const CrewRules& r) {
  const auto set = settings();
  return r.space > 0 ? r.space : set.cloud ? set.crew_space : 0;
}
int64_t FriendServer::new_member_cap() {
  const auto set = settings();
  return set.cloud ? std::min(set.member_cap, set.crew_space) : std::min(set.member_cap, set.multicam_share() - caps_total());
}

int64_t FriendServer::crew_used(int64_t gid) {
  auto& d = *impl_->db;
  std::lock_guard lk(d.mutex());
  Stmt s(d.raw(), "SELECT COALESCE(SUM(CASE WHEN status='uploading' THEN bytes_expected ELSE bytes_received END),0) FROM uploads WHERE group_id=? AND lan=0 AND status<>'deleted'");
  s.bind(1, gid);
  s.step();
  return s.i64(0);
}

bool FriendServer::make_crew_room(int64_t gid, int64_t bytes) {
  const int64_t space = crew_space(crew_rules(gid));
  if (!space) return true;
  while (crew_used(gid) + bytes > space) {
    std::string id;
    {
      auto& d = *impl_->db;
      std::lock_guard lk(d.mutex());
      Stmt s(d.raw(), "SELECT id FROM uploads WHERE group_id=? AND lan=0 AND status NOT IN ('deleted','uploading') ORDER BY created_ms LIMIT 1");
      s.bind(1, gid);
      if (!s.step()) return false;
      id = s.str(0);
    }
    delete_upload(id, "the crew's space is full: oldest removed");
  }
  return true;
}

// Whoever is there longest leads a crew whose leader left. Nobody left: on a server for everyone the crew is over.
void FriendServer::settle_crew(int64_t gid) {
  if (!gid) return;
  auto& d = *impl_->db;
  std::lock_guard lk(d.mutex());
  Stmt s(d.raw(), "SELECT SUM(role='owner'),COUNT(*),COALESCE(MIN(id),0) FROM users WHERE group_id=?");
  s.bind(1, gid);
  s.step();
  if (s.i64(1) == 0) {
    if (!settings().cloud) return;
    d.run("DELETE FROM played WHERE group_id=?", {gid});
    d.run("DELETE FROM requests WHERE group_id=?", {gid});
    d.run("DELETE FROM groups WHERE id=?", {gid});
    audit("server", "closed a crew with nobody left in it");
  } else if (s.i64(0) == 0) {
    d.run("UPDATE users SET role='owner' WHERE id=?", {s.i64(2)});
    d.run("UPDATE groups SET owner_id=? WHERE id=?", {s.i64(2), gid});
  }
}

std::optional<NewUser> FriendServer::start_crew(const std::string& raw, const std::string& shown, std::string* why, std::string* err) {
  auto& d = *impl_->db;
  auto no = [&](const char* w, const std::string& e) { *why = w; *err = e; return std::nullopt; };
  const auto set = settings();
  const std::string crew = trim(raw);
  if (crew.empty() || crew.size() > 40 || std::any_of(crew.begin(), crew.end(), [](unsigned char c) { return c < 32; })) return no("bad_crew_name", "crew names are 1-40 characters");
  std::string bad;
  const std::string name = tidy_display_name(shown, &bad);
  if (name.empty()) return no("bad_name", bad);
  const std::string id = nobody_id();
  {
    std::lock_guard lk(d.mutex());
    Stmt n(d.raw(), "SELECT COUNT(*),COALESCE(SUM(created_ms>?),0) FROM groups");
    n.bind(1, now_ms() - 24 * 3600'000LL);
    n.step();
    if (n.i64(0) >= set.max_crews) return no("full", "there's no room for another crew right now. Try again later");
    if (n.i64(1) >= std::max(20, set.max_crews / 4)) return no("too_many", "a lot of crews were started today. Try again tomorrow");
    Stmt g(d.raw(), "SELECT 1 FROM groups WHERE name=? COLLATE NOCASE");
    g.bind(1, crew);
    if (g.step()) return no("crew_taken", "there's a crew with that name already. Pick another");
    d.run("INSERT INTO groups(name,invite_code,created_ms) VALUES(?,?,?)", {crew, tidy_code(crypto::random_code(10, kCodeAlphabet)), now_ms()});
    const int64_t gid = d.last_id();
    d.run("INSERT INTO users(username,display_name,pass_hash,role,is_admin,group_id,weekly_cap_bytes,must_change_password,created_ms) VALUES(?,?,'','owner',0,?,?,0,?)",
          {id, name, gid, new_member_cap(), now_ms()});
    d.run("UPDATE groups SET owner_id=? WHERE id=?", {d.last_id(), gid});
  }
  audit("server", "a new crew: " + crew);
  auto nu = issue_device(id, err, "");
  if (!nu) *why = "server";
  return nu;
}

bool FriendServer::set_crew(int64_t id, const json& j, std::string* err, const std::string& who) {
  auto& d = *impl_->db;
  auto no = [&](const std::string& e) { if (err) *err = e; return false; };
  if (!j.is_object()) return no("bad request");
  std::string called;
  {
    std::lock_guard lk(d.mutex());
    Stmt s(d.raw(), "SELECT name FROM groups WHERE id=?");
    s.bind(1, id);
    if (!s.step()) return no("no such crew");
    called = s.str(0);
  }
  CrewRules r = crew_rules(id);
  std::string said;
  auto say = [&](const std::string& t) { said += (said.empty() ? "" : ", ") + t; };
  auto number = [&](const char* k) -> std::optional<double> { auto it = j.find(k); return it != j.end() && it->is_number() ? std::optional(it->get<double>()) : std::nullopt; };
  if (auto v = number("space_gb")) {
    if (*v < 0 || *v > 100000) return no("a crew's space is 1 GB or more, or 0 for the usual one");
    r.space = static_cast<int64_t>(*v * static_cast<double>(GB));
    say(r.space ? "its space to " + size_text(r.space) : "its space to the usual one");
  }
  if (auto v = number("places")) {
    if (*v < 0 || *v > 50) return no("a crew has 1 to 50 places, or 0 for the usual number");
    r.places = static_cast<int>(*v);
    say(r.places ? std::format("its places to {}", r.places) : "its places to the usual number");
  }
  if (auto it = j.find("blocked"); it != j.end() && it->is_boolean()) { r.blocked = it->get<bool>(); say(r.blocked ? "it to paused" : "it to running again"); }
  if (auto it = j.find("encode"); it != j.end() && it->is_object()) {
    const std::string how = text(*it, "how", 20);
    if (how == "default") r.encode = CrewRules::Encode::Default;
    else if (how == "off") r.encode = CrewRules::Encode::Off;
    else if (how == "own") {
      r.encode = CrewRules::Encode::Own;
      std::string bad;
      if (!read_target(*it, &r.target, &bad)) return no(bad);
    } else return no("bad request");
    say(how == "off" ? "its videos to stay as they're sent" : how == "own" ? "its videos to " + r.target.label() : "its videos to the usual format");
  }
  if (auto it = j.find("name"); it != j.end() && it->is_string()) {
    const std::string name = trim(it->get<std::string>());
    if (name.empty() || name.size() > 40) return no("crew names are 1-40 characters");
    if (name != called) {
      try { d.run("UPDATE groups SET name=? WHERE id=?", {name, id}); } catch (const std::exception&) { return no("a crew with that name already exists"); }
      say("its name to " + name);
    }
  }
  d.run("UPDATE groups SET space_bytes=?,places=?,blocked=?,encode=? WHERE id=?", {r.space, static_cast<int64_t>(r.places), static_cast<int64_t>(r.blocked), r.encode_json(), id});
  if (!said.empty()) audit(who, "changed the crew " + called + ": " + said);
  make_crew_room(id, 0);
  if (impl_->encoder) impl_->encoder->wake();
  changed();
  return true;
}

int FriendServer::clear_crew(int64_t id, const std::string& who) {
  auto& d = *impl_->db;
  std::vector<std::string> ids;
  std::string called;
  {
    std::lock_guard lk(d.mutex());
    Stmt g(d.raw(), "SELECT name FROM groups WHERE id=?");
    g.bind(1, id);
    if (!g.step()) return 0;
    called = g.str(0);
    Stmt s(d.raw(), "SELECT id FROM uploads WHERE group_id=? AND status<>'deleted'");
    s.bind(1, id);
    while (s.step()) ids.push_back(s.str(0));
  }
  for (auto& x : ids) delete_upload(x, "deleted by " + who);
  audit(who, "deleted the videos of " + called);
  return static_cast<int>(ids.size());
}

bool FriendServer::remove_crew(int64_t id, std::string* err, const std::string& who) {
  auto& d = *impl_->db;
  std::vector<std::string> people;
  std::string called;
  {
    std::lock_guard lk(d.mutex());
    Stmt g(d.raw(), "SELECT name FROM groups WHERE id=?");
    g.bind(1, id);
    if (!g.step()) { if (err) *err = "no such crew"; return false; }
    called = g.str(0);
    Stmt s(d.raw(), "SELECT username,is_admin FROM users WHERE group_id=?");
    s.bind(1, id);
    while (s.step()) {
      if (s.i64(1)) { if (err) *err = "the owner of the server is in this crew"; return false; }
      people.push_back(s.str(0));
    }
  }
  clear_crew(id, who);
  for (auto& p : people) remove_user(p, err, "");  // who they were isn't written down
  d.run("DELETE FROM played WHERE group_id=?", {id});
  d.run("DELETE FROM requests WHERE group_id=?", {id});
  d.run("DELETE FROM groups WHERE id=?", {id});
  audit(who, "removed the crew " + called);
  changed();
  return true;
}

std::string FriendServer::cloud_line() {
  return format_address(parse_address(address()).value_or(Address{"localhost", 8443})) + "/" + impl_->ca_tag;
}

void FriendServer::crew_routes() {
  auto& http = *impl_->http;
  auto& d = *impl_->db;

  auto lead = [this](const httplib::Request& req, httplib::Response& res) -> std::optional<Caller> {
    auto c = auth(req, res, false);
    if (!c) return std::nullopt;
    if (c->role != "owner" || !c->group_id) { error(res, 403, "only the crew's leader can do this"); return std::nullopt; }
    return c;
  };
  // Somebody else in the same crew, and not whoever runs the server.
  auto member = [this, &d](const Caller& c, const std::string& user) {
    std::lock_guard lk(d.mutex());
    Stmt s(d.raw(), "SELECT 1 FROM users WHERE username=? AND group_id=? AND id<>? AND is_admin=0");
    s.bind(1, user).bind(2, c.group_id).bind(3, c.user_id);
    return s.step();
  };

  http.Post("/api/crew/invite", [this, &d, lead](const httplib::Request& req, httplib::Response& res) {
    auto c = lead(req, res);
    if (!c) return;
    const std::string code = tidy_code(crypto::random_code(10, kCodeAlphabet));
    d.run("UPDATE groups SET invite_code=? WHERE id=?", {code, c->group_id});
    audit(c->username, "made a new crew invite");
    changed();
    reply(res, 200, {{"invite", invite_line(code)}});
  });
  http.Post(R"(/api/crew/members/([A-Za-z0-9_.\-]+)/(remove|password|new-pc))", [this, lead, member](const httplib::Request& req, httplib::Response& res) {
    auto c = lead(req, res);
    if (!c) return;
    const std::string user = req.matches[1], what = req.matches[2];
    if (!member(*c, user)) return error(res, 404, "nobody by that name in your crew");
    std::string err;
    if (what == "remove") {
      if (!remove_user(user, &err, c->username)) return error(res, 400, err);
      return reply(res, 200, {{"ok", true}});
    }
    if (what == "password") {
      if (settings().cloud) return error(res, 409, "there are no passwords here. Connect a new PC of theirs instead", "certificate_only");
      auto pw = reset_password(user, &err, c->username);
      return pw ? reply(res, 200, {{"temp_password", *pw}}) : error(res, 404, err);
    }
    auto line = device_line(user, &err, c->username);
    return line ? reply(res, 201, {{"line", *line}, {"hours", 24}}) : error(res, 404, err);
  });

  http.Post("/api/leave", [this, &d](const httplib::Request& req, httplib::Response& res) {
    auto c = auth(req, res, false);
    if (!c) return;
    const std::string src = "password:" + c->username;
    if (locked_out(src)) return error(res, 429, "too many wrong tries. Wait 15 minutes and try again", "locked");
    if (c->admin) return error(res, 400, "you run this server: hand it over first");
    auto b = body_json(req);
    std::string hash;
    {
      std::lock_guard lk(d.mutex());
      Stmt s(d.raw(), "SELECT pass_hash FROM users WHERE id=?");
      s.bind(1, c->user_id);
      if (s.step()) hash = s.str(0);
    }
    if (!settings().cloud && (!b || !crypto::verify_password(text(*b, "password", 1000), hash))) { note_failure(src); return error(res, 401, "that password is wrong", "wrong_password"); }
    std::string err;
    if (!remove_user(c->username, &err, c->username)) return error(res, 400, err);
    d.run("UPDATE audit SET who='someone who left' WHERE who=?", {c->username});
    reply(res, 200, {{"ok", true}});
  });
}

}  // namespace gl::server

// The panel of a server for everyone: a page for whoever runs it, in a browser on the server itself. It shows crews and how much
// room they take, and nothing about the people in them or what they share.
//
// It listens on 127.0.0.1 and nowhere else, so nobody on the internet or the network can knock on it. Programs on the same machine
// can, so every call needs the key from the link (kept after the #, so it's never in a log or sent to another site), and the
// address in the request has to be this machine's, so a web page elsewhere can't talk to it through the browser.
#include "impl.h"
#include "gl/log.h"
#include "gl/version.h"
#include "panel_page.h"
#include "sysinfo.h"

namespace gl::server {

std::string FriendServer::panel_link() {
  const auto port = impl_->db->get_setting("panel_port"), key = impl_->db->get_setting("panel_key");
  if (!settings().cloud || !port || !key || *port == "0") return {};
  return "http://127.0.0.1:" + *port + "/#" + *key;
}

json FriendServer::panel_state() {
  auto& d = *impl_->db;
  const auto set = settings();
  const auto m = machine_info(opt_.data_dir);
  const int64_t now = now_ms();
  json j = {{"settings", set.to_json()}, {"address", address()}, {"cloud_line", cloud_line()}, {"media", status()["media"]}, {"build", build_to_json(this_build())},
            {"uptime_s", (now - impl_->started_ms) / 1000}, {"locked", impl_->vault.ready()}, {"blocked_addresses", impl_->gate->blocked(now)},
            {"machine", {{"cpu_pct", m.cpu_pct}, {"cores", m.cores}, {"ram_total", m.ram_total}, {"ram_free", m.ram_free}, {"disk_total", m.disk_total}, {"disk_free", m.disk_free}}}};
  const auto [in, out] = impl_->transfers.rates();
  const json working = impl_->encoder->status();
  json enc;  // without whose video it is
  for (const char* k : {"available", "progress", "testing", "test", "running_now"}) enc[k] = working[k];
  enc["busy"] = !working.value("current", "").empty();
  if (impl_->updater) j["update"] = impl_->updater->status();
  count_traffic();
  std::lock_guard lk(d.mutex());
  Stmt t(d.raw(), "SELECT in_bytes,out_bytes FROM traffic WHERE month=?");
  t.bind(1, utc_iso(now).substr(0, 7));
  const bool have = t.step();
  j["traffic"] = {{"in_bps", in}, {"out_bps", out}, {"month_in", have ? t.i64(0) : 0}, {"month_out", have ? t.i64(1) : 0}};
  Stmt w(d.raw(), "SELECT COALESCE(SUM(status='ready' AND lan=0 AND kind='multicam' AND encode_state=''),0),COALESCE(SUM(CASE WHEN encode_state='done' AND status='ready' THEN orig_bytes-bytes_received ELSE 0 END),0) FROM uploads");
  w.step();
  enc["waiting"] = w.i64(0);
  enc["saved_bytes"] = w.i64(1);
  j["encoding"] = enc;

  json crews = json::array();
  int64_t promised = 0;
  Stmt g(d.raw(), "SELECT g.id,g.name,"
                  "(SELECT COALESCE(SUM(CASE WHEN status='uploading' THEN bytes_expected ELSE bytes_received END),0) FROM uploads x WHERE x.group_id=g.id AND x.lan=0 AND x.status<>'deleted') FROM groups g ORDER BY g.id DESC");
  while (g.step()) {
    const auto r = crew_rules(g.i64(0));
    const char* how = r.encode == CrewRules::Encode::Off ? "off" : r.encode == CrewRules::Encode::Own ? "own" : "default";
    promised += crew_space(r);
    crews.push_back({{"id", g.i64(0)}, {"name", g.str(1)}, {"used_bytes", g.i64(2)}, {"space_bytes", crew_space(r)},
                     {"own_space_gb", static_cast<double>(r.space) / static_cast<double>(GB)}, {"own_places", r.places}, {"blocked", r.blocked},
                     {"encode", {{"how", how}, {"encode_codec", r.target.codec}, {"encode_height", r.target.height}, {"encode_fps", r.target.fps}, {"encode_quality", r.target.quality}, {"encode_kbps", r.target.kbps}}}});
  }
  j["crews"] = crews;
  j["promised_bytes"] = promised;
  Stmt a(d.raw(), "SELECT ts_ms,COALESCE(who,''),what FROM audit ORDER BY id DESC LIMIT 100");
  j["log"] = json::array();
  while (a.step()) j["log"].push_back({{"ms", a.i64(0)}, {"who", a.str(1)}, {"what", a.str(2)}});
  return j;
}

void FriendServer::start_panel() {
  const bool want = settings().cloud;
  if (!want || impl_->panel) return;
  auto& d = *impl_->db;
  impl_->panel_key = d.get_setting("panel_key").value_or("");
  if (impl_->panel_key.size() < 40) d.set_setting("panel_key", impl_->panel_key = crypto::random_token(24));
  auto p = std::make_unique<httplib::Server>();
  p->new_task_queue = [] { return new httplib::ThreadPool(4); };
  p->set_payload_max_length(64 * 1024);
  // Never beside another program on the same port.
  p->set_socket_options([](socket_t s) {
#ifdef _WIN32
    int on = 1;
    setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&on), sizeof on);
#else
    int on = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
#endif
  });
  const int wish = opt_.panel_port ? opt_.panel_port : opt_.port ? opt_.port + 1 : 0;
  int port = wish && p->bind_to_port("127.0.0.1", wish) ? wish : 0;
  if (!port) {
    p->stop();
    port = p->bind_to_any_port("127.0.0.1");
  }
  if (port <= 0) return log_error("the panel couldn't start");
  impl_->panel_port = port;
  d.set_setting("panel_port", std::to_string(port));

  p->set_pre_routing_handler([this, port](const httplib::Request& req, httplib::Response& res) {
    using H = httplib::Server::HandlerResponse;
    res.set_header("Cache-Control", "no-store");
    res.set_header("X-Content-Type-Options", "nosniff");
    res.set_header("X-Frame-Options", "DENY");
    res.set_header("Referrer-Policy", "no-referrer");
    res.set_header("Content-Security-Policy", "default-src 'none'; style-src 'unsafe-inline'; script-src 'unsafe-inline'; connect-src 'self'; img-src data:; base-uri 'none'; form-action 'none'; frame-ancestors 'none'");
    const std::string host = req.get_header_value("Host");
    if (host != std::format("127.0.0.1:{}", port) && host != std::format("localhost:{}", port)) { error(res, 403, "not here"); return H::Handled; }
    if (req.path == "/") return H::Unhandled;
    const std::string key = req.get_header_value("X-Panel-Key");
    if (key.size() != impl_->panel_key.size() || CRYPTO_memcmp(key.data(), impl_->panel_key.data(), key.size()) != 0) {
      error(res, 401, "open the panel with its own link: gl_server --panel prints it");
      return H::Handled;
    }
    return H::Unhandled;
  });
  p->set_exception_handler([](const httplib::Request&, httplib::Response& res, std::exception_ptr e) {
    try { std::rethrow_exception(e); } catch (const std::exception& x) { log_error("panel: {}", x.what()); } catch (...) {}
    error(res, 500, "something went wrong; the server's log has more");
  });

  p->Get("/", [](const httplib::Request&, httplib::Response& res) { res.set_content(std::string(kPanelPage), "text/html; charset=utf-8"); });
  p->Get("/api/state", [this](const httplib::Request&, httplib::Response& res) { reply(res, 200, panel_state()); });
  static constexpr const char* kWho = "panel";
  p->Post("/api/settings", [this](const httplib::Request& req, httplib::Response& res) {
    auto b = body_json(req);
    std::string err;
    if (!b || !change_settings(*b, &err, kWho)) return error(res, 400, err.empty() ? "bad request" : err);
    reply(res, 200, {{"ok", true}});
  });
  p->Post(R"(/api/crews/(\d{1,15}))", [this](const httplib::Request& req, httplib::Response& res) {
    auto b = body_json(req);
    std::string err;
    if (!b || !set_crew(std::stoll(req.matches[1]), *b, &err, kWho)) return error(res, 400, err.empty() ? "bad request" : err);
    reply(res, 200, {{"ok", true}});
  });
  p->Post(R"(/api/crews/(\d{1,15})/(clear|remove|again))", [this, &d](const httplib::Request& req, httplib::Response& res) {
    const int64_t id = std::stoll(req.matches[1]);
    const std::string what = req.matches[2];
    std::string err;
    if (what == "clear") { clear_crew(id, kWho); return reply(res, 200, {{"ok", true}}); }
    if (what == "again") {  // look once more at what was skipped or failed, with the format as it is now
      d.run("UPDATE uploads SET encode_state='', encode_note='' WHERE group_id=? AND encode_state IN ('failed','skipped')", {id});
      impl_->encoder->wake();
      return reply(res, 200, {{"ok", true}});
    }
    if (!remove_crew(id, &err, kWho)) return error(res, 400, err);
    reply(res, 200, {{"ok", true}});
  });
  p->Post("/api/encoding/(test|run|stop)", [this](const httplib::Request& req, httplib::Response& res) {
    const std::string what = req.matches[1];
    std::string err;
    if (what == "stop") impl_->encoder->stop_job();
    else if (!impl_->encoder->tools().ready()) return error(res, 409, "ffmpeg isn't on this server, so it can't make videos smaller");
    else if (what == "run") impl_->encoder->run_now();
    else if (!impl_->encoder->start_test(&err)) return error(res, 409, err);
    reply(res, 200, {{"ok", true}});
  });
  p->Post("/api/update/(look|install)", [this](const httplib::Request& req, httplib::Response& res) {
    if (!impl_->updater) return error(res, 409, "this server doesn't update itself");
    if (std::string(req.matches[1]) == "look") impl_->updater->look();
    else impl_->updater->install(kWho);
    reply(res, 200, {{"ok", true}});
  });

  impl_->panel = std::move(p);
  impl_->panel_thread = std::thread([s = impl_->panel.get()] { s->listen_after_bind(); });
  impl_->panel->wait_until_ready();
  log_info("the panel is on port {}, on this machine only", port);
}

void FriendServer::stop_panel() {
  if (!impl_->panel) return;
  impl_->panel->stop();
  if (impl_->panel_thread.joinable()) impl_->panel_thread.join();
  impl_->panel.reset();
}

}  // namespace gl::server

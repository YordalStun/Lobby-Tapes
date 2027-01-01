// The crew's pages: who's around and what they shared, asking for clips,
// transfers, and you.
#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <algorithm>
#include <format>
#include "gl/invite.h"
#include "gl/log.h"
#include "gl/packs.h"
#include "gl/util.h"
#include "ui/crew_view.h"

namespace gl::ui {
using nlohmann::json;

namespace {
std::wstring game_of(const std::string& game, const std::string& id) {
  if (!game.empty()) return widen(game);
  if (auto* p = packs::find(id)) return widen(p->name);
  return id.empty() ? L"a game" : widen(id);
}
std::wstring span_text(int64_t a, int64_t b) { return widen(format_duration(a)) + L" \u2013 " + widen(format_duration(b)); }
std::wstring plural(size_t n, const wchar_t* one, const wchar_t* many) { return std::format(L"{} {}", n, n == 1 ? one : many); }
std::string safe_name(std::string s) {
  for (auto& c : s) if (strchr("\\/:*?\"<>|", c) || (unsigned char)c < 32) c = '-';
  return trim(s);
}
std::wstring d_question(bool owner) {
  return std::wstring(L"Disconnect this PC from the crew?\n\nYour recordings stay. You keep your place in the crew, but this PC needs a new-PC line to get back in.") +
         (owner ? L"\n\nYou\u2019re the owner: get that line first (Add another PC, above), or make one on the server with  gl_server --new-device." : L"");
}
}  // namespace

std::wstring CrewView::friend_state(const CrewMember& m) const {
  if (m.state == "in_game") return L"Playing " + game_of(m.game, m.game_id);
  if (m.state == "queue") return L"In the game\u2019s menus";
  if (m.state == "idle") return L"Online";
  return m.last_seen_utc.empty() ? L"Hasn\u2019t been online yet" : L"Last online " + ago(m.last_seen_utc);
}

// ---------------------------------------------------------------- Crew

// "You are now in LAN Mode", for as long as it lasts.
void CrewView::lan_card() {
  if (!lan_.on || (!lan_.here && !share_games_)) return;
  D2D1_RECT_F r = card(x_, y_, w_, 78, lan_.here ? kCyan : 0);
  y_ = r.bottom + 14;
  if (!lan_.here) {  // the owner switched it on, but this PC isn't at the party
    cv_.text(L"LAN Mode is on, but this PC isn\u2019t on the server\u2019s network", {r.left + 20, r.top + 13, r.right - 20, r.top + 37}, 15, kText, 1, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    cv_.text(L"At the party? Plug into the same network as everyone else. Until then your games are shared the usual way.", {r.left + 20, r.top + 41, r.right - 20, r.top + 62}, 13, kMuted);
    return;
  }
  cv_.fill({r.left + 1, r.top + 1, r.right - 1, r.bottom - 1}, kCyan, 0.06f, 11);
  const float side = 200;
  cv_.text(L"You are now in LAN Mode", {r.left + 20, r.top + 11, r.right - side, r.top + 39}, 18, kText, 1, DWRITE_FONT_WEIGHT_SEMI_BOLD);
  cv_.text(share_games_ ? L"Every game goes straight to the crew\u2019s server in full quality, and stays there" : L"Nothing is sent though: sharing your games is off, see You on the left", {r.left + 20, r.top + 43, r.right - side, r.top + 64}, 13, kMuted);
  if (!share_games_) return;
  const std::wstring big = lan_.waiting ? plural((size_t)lan_.waiting, L"game", L"games") + L" on the way" : L"Connected";
  cv_.text(big, {r.right - side, r.top + 14, r.right - 20, r.top + 38}, 14, lan_.waiting ? kText : kGreen, 1, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_TRAILING);
  cv_.text(lan_.waiting ? size_words(lan_.waiting_bytes) : L"everything you played is there", {r.right - side, r.top + 43, r.right - 20, r.top + 64}, 12.5f, kMuted, 1, DWRITE_FONT_WEIGHT_NORMAL,
           DWRITE_TEXT_ALIGNMENT_TRAILING);
}

void CrewView::arrival_cards() {
  for (auto& a : hub_->data().arrivals) {
    D2D1_RECT_F r = card(x_, y_, w_, 92, kGold);
    const std::wstring pc = a.pc.empty() ? L"a new PC" : widen(a.pc);
    const float tr = r.right - 230;
    cv_.text(L"Is this you, on " + pc + L"?", {r.left + 20, r.top + 13, tr, r.top + 37}, 16, kText, 1, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    cv_.text(L"It should show the number " + widen(a.check) + L". Only say yes if it does.", {r.left + 20, r.top + 39, tr, r.top + 59}, 13.5f, kText);
    cv_.text(L"Not you? Say no, and change your password under You.", {r.left + 20, r.top + 61, tr, r.top + 80}, 12.5f, kMuted);
    auto say = [this, id = a.id](bool yes) {
      hub_->call("POST", "/api/arrivals", json{{"id", id}, {"yes", yes}}, [this, yes](const CrewHub::Answer& b) {
        toast(!b.ok ? widen(b.error) : yes ? L"Done. That PC is in within a few seconds." : L"Kept out. Change your password if that wasn\u2019t you.");
        hub_->refresh();
      });
    };
    const float bw = button(r.right - 18, r.top + 30, L"Yes, it\u2019s me", Look::Main, [say] { say(true); }, true);
    button(r.right - 18 - bw - 10, r.top + 30, L"No", Look::Plain, [say] { say(false); }, true);
    y_ = r.bottom + 16;
  }
}

void CrewView::leader_menu(const CrewMember& m) {
  const std::wstring name = widen(m.name);
  const std::string at = "/api/crew/members/" + m.username + "/";
  POINT pt;
  GetCursorPos(&pt);
  HMENU h = CreatePopupMenu();
  AppendMenuW(h, MF_STRING, 1, L"Connect a new PC of theirs");
  if (!hub_->data().cloud) AppendMenuW(h, MF_STRING, 2, L"Give them a one-time password\u2026");
  AppendMenuW(h, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(h, MF_STRING, 3, L"Remove from the crew\u2026");
  const int got = TrackPopupMenu(h, TPM_RETURNCMD | TPM_RIGHTALIGN | TPM_TOPALIGN, pt.x, pt.y, 0, hwnd_, nullptr);
  DestroyMenu(h);
  if (got == 1)
    tell(at + "new-pc", json::object(), L"", [this, name](const json& b) {
      show_secret(L"A new PC for " + name, L"They paste this line in Lobby Tapes \u203a Crew on that PC. It works once, for 24 hours. Send it only to them: whoever pastes it is them.", widen(jstr(b, "line")));
    });
  else if (got == 2 && sure(L"Give " + name + L" a one-time password?\n\nTheir old password stops working and they\u2019re signed out everywhere. They choose a new one when they sign in."))
    tell(at + "password", json::object(), L"", [this, name](const json& b) {
      show_secret(L"One-time password for " + name, L"Tell it to them yourself. They sign in with it once and then choose their own. It isn\u2019t shown again.", widen(jstr(b, "temp_password")));
    });
  else if (got == 3 && sure(L"Remove " + name + L" from the crew?\n\nTheir account and the videos they shared are deleted from the server. Their own recordings stay on their PC.\n\n"
                            L"If they shouldn\u2019t come back, make a new invite too."))
    tell(at + "remove", json::object(), name + L" was removed");
}

void CrewView::paint_crew() {
  const auto& d = hub_->data();
  const auto online = (size_t)std::count_if(d.members.begin(), d.members.end(), [](auto& m) { return m.state != "offline"; });
  const float top = y_;
  title(d.group.empty() ? L"Crew" : widen(d.group),
        d.members.empty() ? (hub_->loaded() ? L"" : L"Looking for your crew\u2026") : std::format(L"{} of {} online \u00b7 you\u2019re {}", online, d.members.size(), widen(d.name)));
  if (d.members.size() > 1)
    button(x_ + w_, top + 6, L"Ask for a clip", Look::Main, [this] { ask_about(""); }, true);

  lan_card();
  if (!d.invite.empty()) {
    const bool alone = d.members.size() < 2;
    D2D1_RECT_F r = card(x_, y_, w_, 74, kCyan);
    cv_.text(alone ? L"Invite your friends" : L"Invite a friend", {r.left + 20, r.top + 12, r.right - 220, r.top + 36}, 15, kText, 1, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    cv_.text(widen(d.invite), {r.left + 20, r.top + 38, r.right - 230, r.top + 60}, 12.5f, kMuted);
    const float cb = button(r.right - 18, r.top + 22, L"Copy invite", alone ? Look::Main : Look::Plain, [this, t = widen(d.invite)] { copy(t, L"Invite copied. Send it to your friend, it works until you make a new one."); }, true);
    if (d.leads) button(r.right - 18 - cb - 8, r.top + 22, L"New\u2026", Look::Plain, [this] {
      if (sure(L"Make a new invite?\n\nThe old line stops working for anyone who hasn\u2019t joined yet. People already in the crew stay in.", false))
        tell("/api/crew/invite", json::object(), L"New invite made. The old one no longer works.");
    }, true);
    y_ = r.bottom;
  }

  // Who's around: online first.
  section(L"Who\u2019s around", d.invite.empty() ? 4 : 22);
  std::vector<const CrewMember*> people;
  for (auto& m : d.members) people.push_back(&m);
  auto rank = [](const CrewMember* m) { return m->state == "in_game" ? 0 : m->state == "queue" ? 1 : m->state == "idle" ? 2 : 3; };
  std::stable_sort(people.begin(), people.end(), [&](auto* a, auto* b) { return rank(a) < rank(b); });
  const int cols = std::max(1, (int)((w_ + 14) / (290 + 14)));
  const float cw = (w_ - (float)(cols - 1) * 14) / (float)cols, ch = 84;
  int i = 0;
  for (auto* m : people) {
    const float cx = x_ + (float)(i % cols) * (cw + 14), cy = y_ + (float)(i / cols) * (ch + 14);
    D2D1_RECT_F r = card(cx, cy, cw, ch);
    const bool you = m->username == d.me;
    avatar(r.left + 40, r.top + ch / 2, 22, widen(m->name), m->state);
    const float tx = r.left + 76, tr = r.right - (you ? 14 : 62);
    const std::wstring called = widen(m->name) + (you ? L"  (you)" : L"") + (m->role == "owner" ? L"  \u2605" : L"");
    const float room = tr - tx - (m->lan ? 44 : 0);
    cv_.text(called, {tx, r.top + 12, tx + room, r.top + 34}, 15, m->state == "offline" ? kMuted : kText, 1, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    if (m->lan) cv_.tag(tx + std::min(room, cv_.text_width(called, 15, DWRITE_FONT_WEIGHT_SEMI_BOLD)) + 8, r.top + 24, L"LAN", kCyan);
    cv_.text(friend_state(*m), {tx, r.top + 33, r.right - 12, r.top + 52}, 13, m->state == "in_game" ? kGreen : kMuted);
    const std::wstring third = !m->build_ok ? L"Has a different version" : m->state == "in_game" ? lasting(m->since_utc) : L"";
    cv_.text(third, {tx, r.top + 52, r.right - 12, r.top + 70}, 12.5f, m->build_ok ? kMuted : kGold);
    if (!you) {
      D2D1_RECT_F b{r.right - 54, r.top + 12, r.right - 12, r.top + 34};
      cv_.fill(b, hover(b) ? kPanel2 : kNight, 1, 11);
      cv_.stroke(b, 0xFFFFFF, hover(b) ? 0.22f : 0.1f, 11);
      cv_.text(L"Ask", b, 12.5f, kText, 1, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
      act(b, [this, who = m->username] { ask_about(who); });
      if (d.leads) {
        D2D1_RECT_F more{r.right - 54, r.top + 44, r.right - 12, r.top + 66};
        cv_.fill(more, hover(more) ? kPanel2 : kNight, 1, 11);
        cv_.stroke(more, 0xFFFFFF, hover(more) ? 0.22f : 0.1f, 11);
        cv_.text(L"\u2022\u2022\u2022", more, 11, kText, 1, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER);
        act(more, [this, one = *m] { leader_menu(one); });
      }
    }
    ++i;
  }
  y_ += (float)((i + cols - 1) / cols) * (ch + 14) - (i ? 14 : 0);
  if (!i) empty_note(hub_->loaded() ? L"Nobody here yet." : L"Asking the server\u2026");

  // What friends shared.
  section(L"Shared with the crew");
  std::vector<const CrewVideo*> vids;
  for (auto& v : d.videos) {
    if (v.owner == d.me) continue;
    // From LAN Mode there's a small copy and the original of the same game: one row, see video_row.
    if (v.kind == "multicam" && std::any_of(d.videos.begin(), d.videos.end(), [&](auto& o) { return o.kind == "game" && o.owner == v.owner && o.session_id == v.session_id && crew_cached(o); })) continue;
    if (v.kind == "game" && !crew_cached(v) && std::any_of(d.videos.begin(), d.videos.end(), [&](auto& o) { return o.kind == "multicam" && o.owner == v.owner && o.session_id == v.session_id; })) continue;
    vids.push_back(&v);
  }
  if (vids.empty())
    empty_note(L"When a friend finishes a game, a 720p copy of their view lands here. If you played the same match, you can switch between your views while you watch. "
               L"Clips they share show up here too.");
  for (auto* v : vids) video_row(*v);
  const auto mine = std::count_if(d.videos.begin(), d.videos.end(), [&](auto& v) { return v.owner == d.me; });
  if (mine) {
    y_ += 4;
    note(std::format(L"You\u2019re sharing {} yourself. Everything is kept for {} days.", plural((size_t)mine, L"video", L"videos"), d.retention_days), kMuted, 13);
  }
}

bool CrewView::video_button(const CrewVideo& v, float right, float y) {
  if (auto t = hub_->transfers().find(v.id); t && t->state < Transfer::Done) {
    const double f = t->total > 0 ? (double)t->done / (double)t->total : 0;
    D2D1_RECT_F bar{right - 150, y + 20, right, y + 26};
    meter(bar, f);
    cv_.text(t->state == Transfer::Running ? std::format(L"{}%  \u00b7  {}", (int)(f * 100), speed_words(t->rate)) : t->state == Transfer::Paused ? std::format(L"{}%  \u00b7  paused", (int)(f * 100)) : L"Next in line",
             {right - 190, y - 4, right, y + 16}, 12.5f, kMuted, 1, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_TRAILING);
    return true;
  }
  if (crew_cached(v)) {
    const bool sync = v.kind != "clip" && was_there && was_there(v);
    button(right, y, sync ? L"\u25b6 Watch in sync" : L"\u25b6 Watch", Look::Main, [this, v] { if (on_watch) on_watch(v); }, true);
    return true;
  }
  button(right, y, L"Download", Look::Plain, [this, v] { hub_->download(v); }, true);
  return false;
}

void CrewView::video_row(const CrewVideo& v) {
  D2D1_RECT_F r = card(x_, y_, w_, 76);
  avatar(r.left + 38, r.top + 38, 20, widen(v.owner_name));
  const float tx = r.left + 72, tr = r.right - 210;
  const std::wstring game = game_of(v.game, v.game_id);
  const std::wstring head = widen(v.owner_name) + L" \u00b7 " + (v.kind == "clip" && !v.title.empty() ? widen(v.title) : game);
  cv_.text(head, {tx, r.top + 9, tr - 44, r.top + 31}, 15, kText, 1, DWRITE_FONT_WEIGHT_SEMI_BOLD);
  if (v.lan) cv_.tag(tx + std::min(cv_.text_width(head, 15, DWRITE_FONT_WEIGHT_SEMI_BOLD), tr - 44 - tx) + 9, r.top + 21, L"LAN", kCyan);
  std::wstring line = local_day(v.start_utc.empty() ? v.shared_utc : v.start_utc) + L" \u00b7 " + widen(format_duration(v.duration_ms)) + L" \u00b7 " + size_words(v.bytes);
  line += v.kind == "clip" ? L" \u00b7 clip from " + game : v.kind == "full" ? L" \u00b7 full quality, " + span_text(v.range_start_ms, v.range_end_ms) : v.kind == "game" ? L" \u00b7 whole game, full quality" : L" \u00b7 whole game";
  cv_.text(line, {tx, r.top + 31, tr, r.top + 50}, 12.5f, kMuted);
  if (v.kind != "clip" && was_there && was_there(v)) cv_.text(L"You were in this match too", {tx, r.top + 49, tr, r.top + 67}, 12.5f, kCyan);
  else if (v.lan) cv_.text(L"From LAN Mode, stays on the server", {tx, r.top + 49, tr, r.top + 67}, 12.5f, kMuted, 0.75f);
  else if (!v.until_utc.empty()) cv_.text(L"Here until " + local_day(v.until_utc, false), {tx, r.top + 49, tr, r.top + 67}, 12.5f, kMuted, 0.75f);
  video_button(v, r.right - 18, r.top + (v.kind == "multicam" && v.lan ? 14.f : 23.f));
  if (v.kind != "multicam" && crew_cached(v)) {
    // A clip is something you may want to keep.
    link(r.right - 210, r.top + 49, L"Save a copy\u2026", [this, v] {
      wchar_t file[MAX_PATH] = {};
      const std::string name = safe_name(v.owner_name + " - " + (v.title.empty() ? v.game.empty() ? "clip" : v.game : v.title)) + ".mp4";
      wcsncpy(file, widen(name).c_str(), MAX_PATH - 1);
      OPENFILENAMEW of{sizeof(of)};
      of.hwndOwner = hwnd_;
      of.lpstrFilter = L"Video (*.mp4)\0*.mp4\0";
      of.lpstrFile = file;
      of.nMaxFile = MAX_PATH;
      of.lpstrDefExt = L"mp4";
      of.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
      if (!GetSaveFileNameW(&of)) return;
      toast(L"Saving a copy\u2026");
      hub_->run([from = crew_cache_file(v.id), to = std::wstring(file)] {
        CrewHub::Answer a;
        std::error_code ec;
        a.ok = fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
        if (!a.ok) a.error = ec.message();
        return a;
      }, [this](const CrewHub::Answer& a) { toast(a.ok ? L"Saved" : L"Couldn\u2019t save it: " + widen(a.error)); });
    }, 12.5f);
  }
  // LAN Mode: the same game in full quality is there too.
  if (v.kind == "multicam" && v.lan)
    for (auto& o : hub_->data().videos) {
      if (o.kind != "game" || o.owner != v.owner || o.session_id != v.session_id) continue;
      if (auto t = hub_->transfers().find(o.id); t && t->state < Transfer::Done)
        cv_.text(std::format(L"Full quality: {}%", t->total > 0 ? t->done * 100 / t->total : 0), {r.right - 210, r.top + 52, r.right - 18, r.top + 70}, 12.5f, kMuted, 1, DWRITE_FONT_WEIGHT_NORMAL,
                 DWRITE_TEXT_ALIGNMENT_TRAILING);
      else {
        const std::wstring t2 = L"Get it in full quality (" + size_words(o.bytes) + L")";
        link(r.right - 18 - cv_.text_width(t2, 12.5f), r.top + 53, t2, [this, o] { hub_->download(o); }, 12.5f);
      }
      break;
    }
  y_ += 86;
}

// ---------------------------------------------------------------- asking

void CrewView::ask_about(const std::string& username) {
  asking_ = true;
  picking_ = false;
  ask_who_ = username;
  if (ask_who_.empty())
    for (auto& m : hub_->data().members) if (m.username != hub_->data().me) { ask_who_ = m.username; break; }
  form_error_.clear();
  form_bad_.clear();
  scroll_ = 0;
  drop_boxes();
  redraw();
  UpdateWindow(hwnd_);
  focus("note");
}

void CrewView::paint_ask() {
  const auto& d = hub_->data();
  link(x_, y_ - 6, L"\u2039  Back", [this] { asking_ = false; form_error_.clear(); drop_boxes(); });
  y_ += 24;
  title(L"Ask for a clip", L"Say which moment. They pick a clip that fits and it\u2019s sent to you.");
  const float in = 24, w = w_ - 2 * in;
  const float eh = form_error_.empty() ? 0 : cv_.para_height(form_error_, w, 13.5f) + 12;
  D2D1_RECT_F r = card(x_, y_, w_, 22 + 78 + 84 + eh + 52);
  const float x = r.left + in;
  float y = r.top + 20;
  cv_.text(L"Who from", {x, y, x + w, y + 22}, 13.5f, kText, 1, DWRITE_FONT_WEIGHT_SEMI_BOLD);
  std::vector<Opt> friends;
  for (auto& m : d.members) if (m.username != d.me) friends.push_back({m.username, widen(m.name)});
  choice_box({x, y + 26, x + std::min(300.f, w), y + 62}, friends, ask_who_, [this](const json& v) { ask_who_ = v.get<std::string>(); redraw(); }, L"Pick a friend");
  y += 80;
  labelled_box("note", x, y, w, L"Which moment", L"That ace on Mirage yesterday", false, L"", 200);
  y += 78;
  y += form_note(x, y, w);
  Click go = busy_ ? Click{} : Click([this] {
    ClipAsk a;
    a.owner = ask_who_;
    a.note = trim(narrow(typed("note")));
    if (a.owner.empty()) return fail(L"Pick who to ask.");
    if (a.note.empty()) return fail(L"Say which moment you\u2019d like.", "note");
    busy_ = true;
    hub_->run([a] {
      CrewHub::Answer r;
      r.ok = ask_for_clip(a, &r.error);
      return r;
    }, [this, who = widen(hub_->data().name_of(a.owner))](const CrewHub::Answer& r) {
      busy_ = false;
      if (!r.ok) return fail(L"Couldn\u2019t ask: " + widen(r.error));
      asking_ = false;
      drop_boxes();
      page_ = Page::Clips;
      hub_->refresh();
      toast(L"Asked " + who + L". You\u2019ll hear when they answer.");
    });
  });
  button(x + w, y, busy_ ? L"Asking\u2026" : L"Ask", Look::Main, go, true);
  enter_ = go;
  y_ = r.bottom + 16;
  note(L"Want an exact stretch of a match you were both in? Open the match, switch to your friend\u2019s view and use \u201cAsk for this minute in full quality\u201d.", kMuted, 13);
}

// ---------------------------------------------------------------- Clips

void CrewView::paint_clips() {
  const auto& d = hub_->data();
  const float top = y_;
  title(L"Clips", L"Ask your friends for a moment, and answer when they ask you.");
  const float bw = d.members.size() > 1 ? button(x_ + w_, top + 6, L"Ask for a clip", Look::Main, [this] { ask_about(""); }, true) + 10 : 0;
  button(x_ + w_ - bw, top + 6, L"Share a clip", Look::Plain, [this] {
    clips_ = local_clips(recordings ? recordings() : MatchFolders());
    picking_ = true;
    pick_for_ = 0;
    scroll_ = 0;
  }, true);

  std::vector<const CrewRequest*> for_me, others, mine, done;
  for (auto& r : d.requests) {
    if (r.needs_me()) for_me.push_back(&r);
    else if (r.for_me && r.open()) others.push_back(&r);
    else if (r.mine && (r.open() || r.status == "approved")) mine.push_back(&r);
    else if (r.mine || r.for_me) done.push_back(&r);
  }
  section(for_me.empty() ? L"For you" : std::format(L"For you ({})", for_me.size()), 0);
  if (for_me.empty() && others.empty()) empty_note(L"Nobody is waiting for a clip from you.");
  for (auto* r : for_me) request_row(*r);
  for (auto* r : others) request_row(*r);

  section(L"You asked");
  if (mine.empty()) empty_note(L"Clips you ask for show up here, ready to watch once your friend has sent them.");
  for (auto* r : mine) request_row(*r);

  if (!done.empty()) {
    section(L"Earlier");
    for (size_t i = 0; i < done.size() && i < 12; ++i) request_row(*done[i]);
  }
}

void CrewView::request_row(const CrewRequest& q) {
  const bool any = q.kind == "any";
  const std::wstring other = widen(q.for_me ? q.requester_name : q.owner_name), game = game_of(q.game, q.game_id);
  std::wstring head, line, state;
  UINT32 col = kMuted;
  if (any) head = q.for_me ? other + L" would like a clip" : L"You asked " + other;
  else head = q.for_me ? other + L" asks for " + span_text(q.range_start_ms, q.range_end_ms) : L"You asked " + other + L" for " + span_text(q.range_start_ms, q.range_end_ms);
  if (!q.note.empty()) line = L"\u201c" + widen(q.note) + L"\u201d";
  if (!any) line += (line.empty() ? L"" : L" \u00b7 ") + game + (q.start_utc.empty() ? L"" : L", " + local_day(q.start_utc));

  if (q.status == "pending") state = q.for_me ? (q.owner_ok ? L"You said yes. It\u2019s sent when you\u2019re not in a game." : any ? L"" : L"In full quality, about " + size_words(q.est_bytes))
                                              : q.owner_ok ? L"They said yes. It\u2019s on its way soon." : L"Waiting for an answer";
  else if (q.status == "uploading") state = std::format(L"{}, {}%", q.for_me ? L"Sending it" : L"They\u2019re sending it", q.bytes > 0 ? q.sent_bytes * 100 / q.bytes : 0), col = kCyan;
  else if (q.status == "awaiting_owner") state = q.for_me ? L"Uploaded. Say yes to let them have it." : L"Waiting for their OK";
  else if (q.status == "approved") state = q.for_me ? L"Sent" : L"It\u2019s here", col = kGreen;
  else if (q.status == "declined") state = q.for_me ? L"You said no" : L"They said no this time";
  else if (q.status == "cancelled") state = q.for_me ? L"They don\u2019t need it any more" : L"You cancelled it";
  else if (q.status == "unavailable") state = q.for_me ? L"That recording isn\u2019t on your PC any more" : L"They don\u2019t have that recording any more";
  else if (q.status == "expired") state = L"No longer on the server";
  if (!q.created_utc.empty() && !q.open()) state += (state.empty() ? L"" : L" \u00b7 ") + local_day(q.created_utc, false);

  D2D1_RECT_F r = card(x_, y_, w_, 80, q.needs_me() ? kGold : 0);
  avatar(r.left + 40, r.top + 40, 20, other);
  const float tx = r.left + 74, tr = r.right - 220;
  cv_.text(head, {tx, r.top + 10, tr, r.top + 32}, 15, kText, 1, DWRITE_FONT_WEIGHT_SEMI_BOLD);
  cv_.text(line, {tx, r.top + 32, tr, r.top + 51}, 13, kText, 0.85f);
  cv_.text(state, {tx, r.top + (line.empty() ? 32 : 52), tr, r.top + (line.empty() ? 52 : 71)}, 12.5f, col);

  float right = r.right - 18;
  const float by = r.top + 25;
  if (q.needs_me()) {
    right -= button(right, by, L"No", Look::Plain, [this, q] { answer(q, false); }, true) + 8;
    if (any) button(right, by, L"Pick a clip", Look::Main, [this, id = q.id] {
      clips_ = local_clips(recordings ? recordings() : MatchFolders());
      picking_ = true;
      pick_for_ = id;
      scroll_ = 0;
    }, true);
    else button(right, by, L"Yes, send it", Look::Main, [this, q] { answer(q, true); }, true);
  } else if (q.for_me && q.open()) {
    button(right, by, L"Changed my mind", Look::Plain, [this, q] { answer(q, false); }, true);
  } else if (q.mine && q.open()) {
    button(right, by, L"Cancel", Look::Plain, [this, id = q.id] {
      hub_->call("POST", std::format("/api/requests/{}/cancel", id), json::object(), [this](const CrewHub::Answer& a) {
        toast(a.ok ? L"Cancelled" : L"Couldn\u2019t cancel it: " + widen(a.error));
        hub_->refresh();
      });
    }, true);
  } else if (q.mine && q.status == "approved") {
    if (const auto* v = hub_->data().video(q.upload_id)) video_button(*v, right, by);
  }
  y_ += 90;
}

void CrewView::answer(const CrewRequest& q, bool yes) {
  hub_->call("POST", std::format("/api/requests/{}/decision", q.id), json{{"approve", yes}}, [this, yes, who = widen(q.requester_name)](const CrewHub::Answer& a) {
    if (!a.ok) toast(L"Couldn\u2019t answer: " + widen(a.error));
    else toast(yes ? L"OK, it\u2019s on its way to " + who : L"Told " + who + L" no");
    hub_->refresh();
    if (yes && hub_->on_wake_sync) hub_->on_wake_sync();  // cut it and send it
  });
}

// ---------------------------------------------------------------- picking one of your own clips

void CrewView::paint_pick() {
  const CrewRequest* q = nullptr;
  for (auto& r : hub_->data().requests) if (r.id == pick_for_) q = &r;
  link(x_, y_ - 6, L"\u2039  Back", [this] { picking_ = false; });
  y_ += 24;
  title(q ? L"Pick a clip for " + widen(q->requester_name) : std::wstring(L"Share a clip with the crew"),
        q ? L"They asked: \u201c" + widen(q->note) + L"\u201d" : std::wstring(L"Everyone in the crew can watch it. It\u2019s sent exactly as you saved it."));
  if (clips_.empty()) {
    empty_note(L"You haven\u2019t saved any clips yet. Open a recording, press \u2702 Make a clip or save one of its highlights, then come back here.");
    return;
  }
  for (auto& c : clips_) {
    D2D1_RECT_F r = card(x_, y_, w_, 62);
    cv_.text(widen(c.title.empty() ? "Clip" : c.title) + L" \u00b7 " + game_of(c.game, c.game_id), {r.left + 20, r.top + 9, r.right - 230, r.top + 31}, 14.5f, kText, 1, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    cv_.text(local_day(c.start_utc) + L" \u00b7 " + widen(format_duration(c.end_ms - c.start_ms)) + L" \u00b7 " + size_words(c.bytes), {r.left + 20, r.top + 31, r.right - 230, r.top + 51}, 12.5f, kMuted);
    const float bw = button(r.right - 18, r.top + 16, q ? L"Send this one" : L"Share", Look::Main, [this, c, id = q ? q->id : 0] { send_clip(c, id); }, true);
    button(r.right - 18 - bw - 8, r.top + 16, L"Play", Look::Plain, [this, f = c.file] { ShellExecuteW(hwnd_, L"open", f.c_str(), nullptr, nullptr, SW_SHOWNORMAL); }, true);
    y_ += 72;
  }
}

void CrewView::send_clip(const LocalClip& c, int64_t request_id) {
  hub_->share(to_outbox(c, request_id));
  picking_ = false;
  page_ = Page::Transfers;
  scroll_ = 0;
  toast(L"It\u2019s on its way");
}

// ---------------------------------------------------------------- Transfers

void CrewView::paint_transfers() {
  const auto& d = hub_->data();
  title(L"Transfers", L"Videos on their way to and from the crew. Sending waits while you play.");
  {
    const double f = d.cap_bytes > 0 ? (double)d.used_bytes / (double)d.cap_bytes : 0;
    D2D1_RECT_F r = card(x_, y_, w_, 86);
    cv_.text(L"Your share of the server", {r.left + 20, r.top + 12, r.right - 220, r.top + 34}, 14.5f, kText, 1, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    cv_.text(size_words(d.used_bytes) + L" of " + size_words(d.cap_bytes), {r.right - 220, r.top + 12, r.right - 20, r.top + 34}, 13.5f, kMuted, 1, DWRITE_FONT_WEIGHT_NORMAL,
             DWRITE_TEXT_ALIGNMENT_TRAILING);
    meter({r.left + 20, r.top + 42, r.right - 20, r.top + 50}, f, f > 0.85);
    cv_.text(std::format(L"Copies of your games go after {} days, or sooner to make room for new ones. Your own recordings are never touched.", d.retention_days),
             {r.left + 20, r.top + 56, r.right - 20, r.top + 76}, 12.5f, kMuted);
    y_ = r.bottom;
  }
  const auto all = hub_->transfers().list();
  std::vector<const Transfer*> now, done;
  for (auto& t : all) (t.state < Transfer::Done ? now : done).push_back(&t);
  auto row = [&](const Transfer& t) {
    const bool live = t.state < Transfer::Done;
    D2D1_RECT_F r = card(x_, y_, w_, live ? 74 : 56);
    cv_.circle({r.left + 34, r.top + (live ? 37.f : 28.f)}, 15, t.state == Transfer::Failed ? kRed : t.state == Transfer::Done ? kGreen : kPanel2, live ? 1.f : 0.25f);
    cv_.text(t.state == Transfer::Failed ? L"!" : t.state == Transfer::Done ? L"\u2713" : t.up ? L"\u2191" : L"\u2193", {r.left + 19, r.top + (live ? 22.f : 13.f), r.left + 49, r.top + (live ? 52.f : 43.f)},
             15, t.state == Transfer::Failed ? kRed : t.state == Transfer::Done ? kGreen : kCyan, 1, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
    const float tx = r.left + 62, tr = r.right - 120;
    const std::wstring with = t.with.empty() ? L"" : t.up ? (t.with.rfind("your view", 0) == 0 ? L" \u00b7 " + widen(t.with) : L" \u00b7 for " + widen(t.with)) : L" \u00b7 from " + widen(t.with);
    cv_.text(widen(t.title) + with, {tx, r.top + 8, tr, r.top + 30}, 14.5f, kText, 1, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    const double f = t.total > 0 ? (double)t.done / (double)t.total : 0;
    std::wstring line;
    switch (t.state) {
      case Transfer::Waiting: line = L"Waiting for its turn"; break;
      case Transfer::Preparing: line = std::format(L"Getting it ready, {}%", (int)(f * 100)); break;
      case Transfer::Running:
        line = std::format(L"{} of {} \u00b7 {}", size_words(t.done), size_words(t.total), speed_words(t.rate));
        if (t.rate > 20'000 && t.total > t.done) {
          const int64_t s = (int64_t)((double)(t.total - t.done) / t.rate);
          line += s < 60 ? L" \u00b7 less than a minute left" : std::format(L" \u00b7 about {} min left", (s + 59) / 60);
        }
        break;
      case Transfer::Paused: line = widen(t.note.empty() ? "Paused" : t.note); break;
      case Transfer::Done: line = (t.up ? L"Sent" : L"Downloaded") + (t.total > 1000 ? L" \u00b7 " + size_words(t.total) : L""); break;
      case Transfer::Failed: line = widen(t.note); break;
    }
    cv_.text(line, {tx, r.top + 30, tr, r.top + 49}, 12.5f, t.state == Transfer::Failed ? kGold : kMuted);
    if (live) {
      meter({tx, r.top + 56, r.right - 20, r.top + 61}, f);
      button(r.right - 18, r.top + 14, L"Cancel", Look::Plain, [this, t] {
        if (t.up && t.key.rfind("req:", 0) == 0 && !sure(L"Stop sending this clip? Your friend is told you said no.", false)) return;
        hub_->cancel(t.key);
      }, true);
    } else if (!t.up && t.state == Transfer::Failed) {
      if (const auto* v = d.video(t.key)) button(r.right - 18, r.top + 13, L"Try again", Look::Plain, [this, v = *v] { hub_->download(v); }, true);
    } else if (!t.up) {
      if (const auto* v = d.video(t.key)) button(r.right - 18, r.top + 13, L"\u25b6 Watch", Look::Main, [this, v = *v] { if (on_watch) on_watch(v); }, true);
    }
    y_ += (live ? 74 : 56) + 10;
  };
  section(L"Now");
  if (now.empty()) empty_note(L"Nothing is being sent or downloaded.");
  for (auto* t : now) row(*t);
  if (!done.empty()) {
    section(L"Finished");
    link(x_ + 90, y_ - 32, L"Clear the list", [this] { hub_->transfers().clear_finished(); });
    for (auto* t : done) row(*t);
  }

  section(L"On this PC");
  const fs::path dir = crew_cache_file("x").parent_path();
  static int64_t size = 0, files = 0, looked = 0;  // counted now and then, not on every redraw
  if (!looked || steady_ms() - looked > 5000) {
    looked = steady_ms();
    size = files = 0;
    std::error_code ec;
    for (auto& e : fs::directory_iterator(dir, ec))
      if (e.is_regular_file(ec) && e.path().extension() == L".mp4") size += (int64_t)e.file_size(ec), ++files;
  }
  D2D1_RECT_F r = card(x_, y_, w_, 58);
  cv_.text(hub_->demo() ? std::wstring(L"4 downloaded videos, 1.2 GB") : files ? std::format(L"{}, {}", plural((size_t)files, L"downloaded video", L"downloaded videos"), size_words(size)) : std::wstring(L"No downloaded videos"),
           {r.left + 20, r.top, r.right - 260, r.bottom}, 14, kText);
  float right = r.right - 18;
  if (files) {
    right -= button(right, r.top + 14, L"Delete them\u2026", Look::Danger, [this, dir] {
      if (!sure(L"Delete the videos you downloaded from friends from this PC?\n\nThe ones still on the server can be downloaded again. Your own recordings aren\u2019t touched.")) return;
      std::error_code ec;
      int kept = 0;
      for (auto& e : fs::directory_iterator(dir, ec)) {
        std::error_code one;
        if (e.is_regular_file(one) && e.path().extension() == L".mp4") { fs::remove(e.path(), one); kept += (bool)one; }
      }
      looked = 0;
      toast(kept ? L"Some are being played right now and were kept" : L"Deleted");
    }, true) + 8;
  }
  button(right, r.top + 14, L"Open folder", Look::Plain, [this, dir] {
    std::error_code ec;
    fs::create_directories(dir, ec);
    ShellExecuteW(hwnd_, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
  }, true);
  y_ += 58;
}

// ---------------------------------------------------------------- You

// Asks where to put it first: a file that was made and then not kept would only have ended the one before.
void CrewView::save_key(const std::string& pin) {
  wchar_t path[MAX_PATH] = L"Lobby Tapes - my other PC.tapekey";
  OPENFILENAMEW of{sizeof of};
  of.hwndOwner = hwnd_;
  of.lpstrFilter = L"Lobby Tapes key (*.tapekey)\0*.tapekey\0";
  of.lpstrDefExt = L"tapekey";
  of.lpstrFile = path;
  of.nMaxFile = MAX_PATH;
  of.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
  if (!GetSaveFileNameW(&of)) return;
  hub_->call("POST", "/api/export", json{{"pin", pin}}, [this, file = fs::path(path)](const CrewHub::Answer& a) {
    if (!a.ok) return toast(L"Couldn\u2019t make the file: " + widen(a.error));
    std::string err;
    const json key = {{"type", "lobbytapes-key"}, {"schema", 1}, {"line", jstr(a.body, "line")}};
    if (!atomic_write(file, key.dump(2), &err)) return toast(L"Couldn\u2019t save it there: " + widen(err));
    exporting_ = false;
    drop_boxes();
    toast(L"Saved. On the other PC: Crew, \u201cI have a file from my other PC\u201d.");
  });
}

void CrewView::paint_you() {
  const auto& d = hub_->data();
  title(L"You", d.cloud ? L"In " + widen(d.group) + L". The server knows this PC by its certificate." : L"Signed in to " + widen(d.group) + L" as " + widen(d.me) + (d.is_admin ? L" \u00b7 owner" : L""));
  const float in = 22;
  {
    D2D1_RECT_F r = card(x_, y_, w_, 118);
    avatar(r.left + 48, r.top + 58, 27, widen(d.name));
    const float x = r.left + 96, w = std::min(340.f, r.right - x - 120);
    labelled_box("name", x, r.top + 16, w, L"The name your crew sees", L"", false, widen(d.name), 24);
    button(x + w + 12, r.top + 46, L"Save", Look::Main, [this] {
      std::string why;
      const std::string name = tidy_display_name(narrow(typed("name")), &why);
      if (name.empty()) return toast(widen(why));
      hub_->call("POST", "/api/profile", json{{"name", name}}, [this](const CrewHub::Answer& a) {
        toast(a.ok ? L"Saved. Your crew sees it right away." : widen(a.error));
        if (a.ok) drop_boxes();
        hub_->refresh();
      });
    });
    y_ = r.bottom;
  }

  section(L"Sharing");
  row_toggle(L"Share my games with the crew", L"After each game a small 720p copy of your view is sent, so friends can watch it. Clips are only sent when you say so.", share_games_, [this](bool on) {
    share_games_ = on;
    if (on_share_games) on_share_games(on);
  });

  if (!d.cloud) {
  section(L"Password");
  {
    const float gap = 16, w = (w_ - 2 * in - 2 * gap) / 3;
    const float eh = form_error_.empty() ? 0 : cv_.para_height(form_error_, w_ - 2 * in, 13.5f) + 12;
    D2D1_RECT_F r = card(x_, y_, w_, 18 + 78 + eh + 46);
    float y = r.top + 14;
    labelled_box("old", r.left + in, y, w, L"Password now", L"", true);
    labelled_box("new", r.left + in + w + gap, y, w, L"New password", L"At least 8 characters", true);
    labelled_box("again", r.left + in + 2 * (w + gap), y, w, L"New password again", L"", true);
    y += 78;
    y += form_note(r.left + in, y, w_ - 2 * in);
    button(r.right - in, y, busy_ ? L"Saving\u2026" : L"Change password", Look::Plain, busy_ ? Click{} : Click([this] {
      const std::string old = narrow(typed("old")), pw = narrow(typed("new"));
      if (old.empty()) return fail(L"Type the password you use now.", "old");
      if (pw.size() < 8) return fail(L"Use a password of at least 8 characters.", "new");
      if (narrow(typed("again")) != pw) return fail(L"The two passwords aren\u2019t the same.", "again");
      busy_ = true;
      form_error_.clear();
      hub_->run([old, pw] {
        CrewHub::Answer a;
        ServerApi api;
        a.ok = api.open(&a.error) && api.change_password(old, pw, &a.error);
        return a;
      }, [this](const CrewHub::Answer& a) {
        busy_ = false;
        if (!a.ok) return fail(L"Not changed: " + widen(a.error), a.error.find("wrong") != std::string::npos ? "old" : "");
        drop_boxes();
        toast(L"Password changed. Your other PCs need the new one too.");
      });
    }), true);
    y_ = r.bottom;
  }
  }

  section(L"Your PCs");
  for (auto& p : d.pcs) {
    D2D1_RECT_F r = card(x_, y_, w_, 50);
    cv_.text(p.this_pc ? L"This PC" : L"Another PC", {r.left + in, r.top, r.left + 200, r.bottom}, 14, kText, 1, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    cv_.text(L"Added " + local_day(p.added_utc, false) + L" \u00b7 works until " + local_day(p.expires_utc, false), {r.left + 140, r.top, r.right - in, r.bottom}, 13, kMuted, 1, DWRITE_FONT_WEIGHT_NORMAL,
             DWRITE_TEXT_ALIGNMENT_TRAILING);
    y_ += 58;
  }
  if (d.cloud) {
    note(L"There\u2019s no password that could let you back in. Save a file for your other PCs and keep it somewhere safe, also in case this PC breaks.", kMuted, 13.5f);
    y_ += 8;
  }
  y_ += 4;
  const float aw = button(x_, y_, L"Add another PC", Look::Plain, [this] {
    hub_->call("POST", "/api/new-pc", json::object(), [this](const CrewHub::Answer& a) {
      if (!a.ok) return toast(L"Couldn\u2019t make a line: " + widen(a.error));
      show_secret(L"Add another PC of yours", L"On that PC, open Lobby Tapes \u203a Crew and paste this line. " + std::wstring(hub_->data().cloud ? L"Whoever pastes it is you" : L"It asks for your password") + L". The line works once, for 24 hours. Keep it to yourself.",
                  widen(jstr(a.body, "line")));
      hub_->refresh();
    });
  });
  if (d.can_export) button(x_ + aw + 10, y_, L"Save a file for other PCs\u2026", d.cloud ? Look::Main : Look::Plain, [this] {
    if (!hub_->data().cloud) return save_key("");
    exporting_ = !exporting_;
    form_error_.clear();
    redraw();
    UpdateWindow(hwnd_);
    if (exporting_) focus("pin");
  });
  y_ += 38;
  if (exporting_ && d.cloud) {
    D2D1_RECT_F r = card(x_, y_ + 8, w_, 104, kCyan);
    cv_.text(L"Choose a PIN. The file only opens with it, and five wrong tries end it. A new file ends the one you saved before.", {r.left + in, r.top + 12, r.right - in, r.top + 34}, 13.5f, kText);
    box("pin", {r.left + in, r.top + 46, r.left + in + 220, r.top + 84}, L"At least 6 characters", true);
    box("pin2", {r.left + in + 232, r.top + 46, r.left + in + 452, r.top + 84}, L"The same again", true);
    Click go = [this] {
      const std::string pin = narrow(typed("pin"));
      if (pin.size() < 6) return toast(L"Use at least 6 characters.");
      if (narrow(typed("pin2")) != pin) return toast(L"The two PINs aren\u2019t the same.");
      save_key(pin);
    };
    button(r.left + in + 464, r.top + 50, L"Save\u2026", Look::Main, go);
    enter_ = go;
    y_ = r.bottom + 10;
  }

  section(L"This PC");
  const float bw = d.cloud ? -10.f : button(x_, y_, L"Sign out", Look::Plain, [this] {
    if (!sure(L"Sign out of the crew on this PC? You can sign in again with your password.", false)) return;
    ServerApi api;
    if (api.open(nullptr)) api.forget_credentials();
    if (on_account) on_account();
    drop_boxes();
    hub_->refresh();
  });
  button(x_ + bw + 10, y_, L"Disconnect from this crew\u2026", Look::Danger, [this] {
    if (!sure(d_question(hub_->data().is_admin))) return;
    leave_server();
    if (on_account) on_account();
    page_ = Page::Crew;
    drop_boxes();
    hub_->refresh();
  });
  y_ += 40;

  if (!d.can_leave) return;
  section(L"Leave for good");
  note(L"Deletes your account and every video you shared from the server. Your own recordings stay on this PC.", kMuted, 13.5f);
  y_ += 8;
  const bool ask = !d.cloud;
  if (ask) box("leave", {x_, y_, x_ + 260, y_ + 38}, L"Your password", true);
  button(ask ? x_ + 272 : x_, y_ + 4, L"Leave and delete\u2026", Look::Danger, [this, ask] {
    const std::string pw = ask ? narrow(typed("leave")) : std::string();
    if (ask && pw.empty()) return toast(L"Type your password first.");
    if (!sure(L"Leave the crew and delete your account?\n\nYour name and the videos you shared are gone from the server at once. This can\u2019t be undone.")) return;
    hub_->call("POST", "/api/leave", json{{"password", pw}}, [this](const CrewHub::Answer& a) {
      if (!a.ok) return toast(L"That didn\u2019t work: " + widen(a.error));
      leave_server();
      if (on_account) on_account();
      page_ = Page::Crew;
      drop_boxes();
      toast(L"You\u2019re out, and everything you shared is deleted.");
      hub_->refresh();
    });
  });
  y_ += 52;
}

}  // namespace gl::ui

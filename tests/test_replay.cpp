#include "testing.h"
#include <cmath>
#include <filesystem>
#include "gl/config.h"
#include "gl/replay_layout.h"
#include "gl/themes.h"
#include "gl/util.h"

using namespace gl;
using replay::Box;

static bool within(const Box& in, const Box& b) { return b.x >= in.x - 0.6f && b.y >= in.y - 0.6f && b.right() <= in.right() + 0.6f && b.bottom() <= in.bottom() + 0.6f; }

TEST("replay: the deck fits every screen, in every size, wherever it's put") {
  const std::pair<int, int> screens[] = {{1024, 768}, {1280, 720}, {1280, 800}, {1280, 1024}, {1366, 768}, {1600, 900}, {1920, 1080}, {1920, 1200}, {2256, 1504}, {2560, 1080}, {2560, 1440},
                                         {3440, 1440}, {3840, 1600}, {3840, 2160}, {5120, 1440}, {5120, 2880}, {7680, 4320}, {1080, 1920}, {1440, 2560}, {640, 480}, {480, 270}};
  for (auto [w, h] : screens)
    for (float aspect : {16 / 9.f, 4 / 3.f, 21 / 9.f, 32 / 9.f, 9 / 16.f}) {
      float last = 0;
      for (int size = 0; size < 3; ++size)
        for (auto [px, py] : {std::pair{0.f, 0.f}, {1.f, 0.2f}, {0.5f, 1.f}, {1.f, 1.f}}) {
          const Box area{(float)-w, 120, (float)w, (float)h};  // a second screen, left of the first
          const auto d = replay::lay_out(area, aspect, size, px, py);
          const Box own{0, 0, d.at.w, d.at.h};
          CHECK(within(area, d.at));
          CHECK(within(own, d.video) && within(own, d.close) && within(own, d.sound) && within(own, d.reel_l) && within(own, d.reel_r) && within(own, d.line) && within(own, d.grab));
          CHECK(std::fabs(d.video.w / d.video.h - aspect) < aspect * 0.03f);         // the picture keeps its shape
          CHECK(d.sound.x >= 0 && d.sound.right() <= d.sizes[0].x && d.sizes[0].right() <= d.sizes[1].x && d.sizes[2].right() <= d.close.x);
          CHECK(d.close.bottom() <= d.video.y && d.reel_l.right() < d.line.x && d.line.right() < d.reel_r.x);
          if (w >= 1024) CHECK(13 * d.u >= 11.4f && d.close.w >= 21 && d.line.w > 90);  // large enough to read and to hit
          if (px == 0 && w >= 1024) { CHECK(d.at.w >= last); last = d.at.w; }
        }
    }
}

TEST("replay: only the video gets larger, what's around it stays as it is") {
  for (auto [w, h] : {std::pair{1280, 720}, {1366, 768}, {1920, 1080}, {2560, 1440}, {3440, 1440}, {3840, 2160}, {1080, 1920}}) {
    const Box area{0, 0, (float)w, (float)h};
    const auto s = replay::lay_out(area, 16 / 9.f, 0, 1, 0), m = replay::lay_out(area, 16 / 9.f, 1, 1, 0), l = replay::lay_out(area, 16 / 9.f, 2, 1, 0);
    CHECK(s.video.w < m.video.w && m.video.w < l.video.w);
    for (auto& d : {m, l}) {
      CHECK(d.u == s.u && d.small == s.small && d.reel_l.w == s.reel_l.w && d.reel_r.h == s.reel_r.h && d.close.w == s.close.w && d.line.h == s.line.h);
      CHECK(std::fabs(d.strip.h - s.strip.h) < 1.1f && d.video.y == s.video.y);
      CHECK(std::fabs((d.at.w - d.close.right()) - (s.at.w - s.close.right())) < 0.1f);  // the button you press stays under the mouse
      CHECK(std::fabs(d.at.x + d.sizes[2].x - s.at.x - s.sizes[2].x) < 1.1f);
    }
  }
}

TEST("replay: it stays where you put it, also on another screen") {
  const Box a{0, 0, 2560, 1440}, b{0, 0, 1920, 1080};
  const auto d = replay::lay_out(a, 16 / 9.f, 1, 1, 0.2f);
  float x = 0, y = 0;
  replay::place_of(a, d, 700, 500, &x, &y);
  const auto e = replay::lay_out(a, 16 / 9.f, 1, x, y);
  CHECK(std::fabs(e.at.x - 700) < 1.5f && std::fabs(e.at.y - 500) < 1.5f);
  replay::place_of(a, d, 99999, -50, &x, &y);  // past the edges: at the edge
  CHECK(x == 1 && y == 0);
  const auto f = replay::lay_out(b, 16 / 9.f, 1, 1, 1);
  CHECK(f.at.right() <= 1920 && f.at.bottom() <= 1080 && f.at.right() > 1890);
  const auto odd = replay::lay_out(b, NAN, 9, NAN, NAN);  // a broken settings file
  CHECK(within(b, odd.at));
}

TEST("replay: the timeline under the mouse") {
  const auto d = replay::lay_out({0, 0, 1920, 1080}, 16 / 9.f, 1, 1, 0);
  CHECK_EQ(replay::along(d, d.line.x - 80), 0.f);
  CHECK_EQ(replay::along(d, d.line.right() + 80), 1.f);
  CHECK(std::fabs(replay::along(d, d.line.x + d.line.w / 4) - 0.25f) < 0.001f);
}

TEST("replay: its settings are kept, and off to begin with") {
  auto c = Config::defaults();
  for (auto& g : c.replay_list()) CHECK(!g.on);
  CHECK_EQ(c.replay_list().size(), size_t{2});  // the ones with a game pack are always there
  c.replay_size = "l", c.replay_x = 0.25, c.replay_y = 0.75, c.replay_sound = false, c.hotkey_replay = "F7";
  const auto r = config_from_json(config_to_json(c));
  CHECK(r.replay_size == "l" && r.replay_x == 0.25 && r.replay_y == 0.75 && !r.replay_sound && r.hotkey_replay == "F7");
  auto j = config_to_json(c);
  j["replay"]["size"] = "huge", j["replay"]["x"] = -3, j["replay"]["y"] = 40;
  const auto b = config_from_json(j);
  CHECK(b.replay_size == "m" && b.replay_x == 1 && b.replay_y == 0.2);
}

static std::string with_replay(const std::string& r) {
  const std::string sum(64, 'a');
  return R"({"schema":1,"serial":1,"themes":[{"id":"a","name":"A","line":"b","version":1,"min_build":0,"replay":)" + r + R"(,"files":[{"name":"library.jpg","size":10,"sha256":")" + sum + R"("}]}]})";
}

TEST("replay: how it opens in a theme") {
  const std::string file = R"("name":"replay.png","size":5,"sha256":")" + std::string(64, 'b') + R"(")";
  const auto x = themes::read_index(with_replay("{" + file + R"(,"across":true,"reveal":[0.1,0.4],"pieces":[{"at":[0,0,40,20],"time":[0.5,1],"way":[[0,0,0,0.1,0,0],[1,1,0.5,0.3,90,1]]},
    {"at":[40,0,10,10],"time":[0,0.5],"stays":true,"way":[[0,0,0,0.1,0,1],[1,0.2,0.2,0.1,0,1]]}]})"));
  CHECK(x && x->themes.size() == 1);
  const auto& r = x->themes[0].replay;
  CHECK(r.across && r.pieces.size() == 2 && r.picture.name == "replay.png" && x->themes[0].size() == 15);
  const auto half = themes::flight_at(r.pieces[0], 1.0f);
  CHECK(std::fabs(half.x - 0.5f) < 0.001f && std::fabs(half.wide - 0.2f) < 0.001f && std::fabs(half.turn - 45) < 0.01f && std::fabs(half.seen - 0.5f) < 0.001f);
  CHECK(themes::flight_at(r.pieces[0], 0.2f).seen == 0 && themes::flight_at(r.pieces[0], 1.6f).seen == 0);
  CHECK(themes::flight_at(r.pieces[1], 99).seen == 1 && std::fabs(themes::flight_at(r.pieces[1], 99).x - 0.2f) < 0.001f);
  // Nonsense: the theme is still there, and the replay opens plainly.
  for (const std::string bad : {std::string("7"), "{" + file + "}", "{" + file + R"(,"pieces":[{"at":[0,0,40,20],"time":[0,1],"way":[]}]})",
                                "{" + file + R"(,"pieces":[{"at":[0,0,40,20],"time":[0,1],"way":[[0.5,0,0,0.1,0,1],[0.2,0,0,0.1,0,1]]}]})",
                                std::string(R"({"name":"../x.png","size":5,"sha256":"b","pieces":[]})")}) {
    const auto y = themes::read_index(with_replay(bad));
    CHECK(y && y->themes.size() == 1 && y->themes[0].replay.pieces.empty() && y->themes[0].replay.picture.name.empty());
  }
}

TEST("replay: our own themes open it") {
  const auto file = std::filesystem::path(GL_THEMES_DIR) / "index.json";
  if (!std::filesystem::exists(file)) return;  // the tests on Windows run without the project next to them
  const auto x = themes::read_index(read_file(file).value_or(""));
  CHECK(x && x->themes.size() >= 2);
  for (auto& t : x->themes) CHECK(!t.replay.picture.name.empty() && !t.replay.pieces.empty());
}

TEST("replay: on or off, game by game") {
  auto c = Config::defaults();
  CHECK(c.know_game("rocket-league", "Rocket League") && !c.know_game("rocket-league", "Rocket League") && !c.know_game("", "x"));
  c.know_game("hades-ii", "Hades II");
  CHECK(!c.replay_in("rocket-league") && !c.replay_in("nothing") && !c.replay_in(""));
  c.set_replay_in("hades-ii", "Hades II", true);
  c.set_replay_in("lol", "League of Legends", true);
  c.set_replay_in("cs2", "Counter-Strike 2", true);
  c.set_replay_in("cs2", "Counter-Strike 2", false);
  const auto r = config_from_json(config_to_json(c));
  CHECK(r.replay_in("hades-ii") && r.replay_in("lol") && !r.replay_in("cs2") && !r.replay_in("rocket-league"));
  const auto l = r.replay_list();
  CHECK_EQ(l.size(), size_t{4});
  CHECK(l[0].id == "lol" && l[0].on && l[1].id == "cs2" && !l[1].on && l[2].name == "Hades II" && l[2].on && l[3].name == "Rocket League" && !l[3].on);
  auto j = config_to_json(c);  // by hand, and wrong
  j["replay"]["games"] = {{{"id", 7}, {"name", "x"}, {"on", true}}, 3, {{"id", "a"}, {"name", "A"}, {"on", "yes"}}, {{"id", "b"}}, {{"id", "c"}, {"name", ""}, {"on", true}}};
  const auto b = config_from_json(j);
  CHECK(!b.replay_in("a") && b.replay_in("c") && b.replay_games.size() == 2);
}

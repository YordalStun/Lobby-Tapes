#pragma once
#include <cstdint>
#include <string>
#include <nlohmann/json.hpp>

namespace gl::server {

struct Options;

// How shared games are made smaller. 0 = leave as it is.
struct EncodeTarget {
  std::string codec = "h264";        // h264 | hevc | av1
  int height = 0;                    // 1080, 720, 540, 480...
  int fps = 0;                       // 60, 30...
  std::string quality = "balanced";  // small | balanced | high, or a fixed kbps below
  int kbps = 0;                      // over 0: this video bitrate instead of a quality
  std::string label() const;         // "H.264, 720p, 30 fps, balanced"
};

// What one crew has of its own; 0 or nothing: as set for everybody.
struct CrewRules {
  int64_t space = 0;
  int places = 0;
  bool blocked = false;
  enum class Encode { Default, Off, Own } encode = Encode::Default;
  EncodeTarget target;
  std::string encode_json() const;                 // as it's kept in the database
  void read_encode(const std::string& text);
};
bool read_target(const nlohmann::json& j, EncodeTarget* t, std::string* err);  // encode_codec, _height, _fps, _quality, _kbps

// What the owner can change while the server runs (Admin in the app). Kept in
// the database as one JSON value; the first values come from Options.
struct RunSettings {
  std::string public_address;  // what friends connect to; empty = the address from setup
  int64_t media_cap = 0, full_reserve = 0, member_cap = 0;  // bytes
  int retention_days = 7;
  int max_members = 5;
  double in_mbps = 0, out_mbps = 0;  // friends sending / friends downloading; 0 = no limit
  bool encode_on = false;
  int encode_start = 60, encode_end = 420;  // minutes after midnight, on the owner's clock
  bool encode_wait_games = true;            // hold off while anyone in the crew is in a game
  EncodeTarget target;
  // LAN Mode: PCs on this network send their original recordings as soon as a match ends. What they
  // send then has no limits, isn't made smaller and stays until the owner deletes it.
  bool lan_mode = false;
  int64_t lan_since_ms = 0;  // when it was last switched on
  // A server for everyone: whoever has the app can start a crew here. Each crew then has a space of its own, LAN Mode is out
  // of the question, and the server is looked after from its own panel (panel.cpp) instead of by someone in a crew.
  bool cloud = false;
  bool open_crews = true;  // new crews are welcome. Off: the ones that are here carry on, with all of the above
  int64_t crew_space = 20LL * 1024 * 1024 * 1024;  // for one crew, unless it was given another
  int max_crews = 200;
  bool lock_videos = false;  // videos are encrypted on the drive (vault.h); always for a server for everyone
  bool locks() const { return lock_videos || cloud; }
  bool auto_update = true;  // the server installs new versions of itself when nobody needs it
  int utc_offset_min = 0;  // the owner's clock; their app keeps it up to date

  int64_t multicam_share() const { return media_cap - full_reserve; }
  static RunSettings from_options(const Options& o);
  nlohmann::json to_json() const;
  // Takes the fields present in `j`. False (with a sentence) when one is out of range; nothing changes then.
  bool apply(const nlohmann::json& j, std::string* err);
};

// One change in words, for the owner's log: "changed how long videos are kept to 7 days".
std::string setting_label(const std::string& key, const RunSettings& s);

int minutes_of_day(int64_t unix_ms, int utc_offset_min);

}  // namespace gl::server

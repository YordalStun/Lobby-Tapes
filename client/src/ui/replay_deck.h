#pragma once
#include <windows.h>
#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "gl/themes.h"
#include "../replay_ring.h"

namespace gl::ui {

// What the deck tells the app (WM message, lParam: ReplayNews*, owned by the receiver).
struct ReplayNews {
  enum What {
    Changed,        // the size, the place or the sound was changed: remember it
    Saved,          // a clip: `file`, from_ms to to_ms of the recording
    NotSaved,       // `text` says why
    KeyTaken,       // another app has that key: `text`
    NeedsBorderless,// the game may have the whole screen to itself, then the deck can't be seen
    NothingYet,     // the recording has only just begun
    CantShow        // the log says why
  } what = Changed;
  std::string size;
  float x = 1, y = 0;
  bool sound = true;
  std::filesystem::path file;
  int64_t from_ms = 0, to_ms = 0;
  std::string text, recording;
};

// The instant replay: a tape deck over the game with the last 20 seconds in it. It lives on a thread of its own, so the
// key that hides it works whatever the rest of the app is doing. It never takes the keyboard from the game.
class ReplayDeck {
 public:
  struct Setup {
    std::string key, key_back, key_slow, key_save;  // the last three only while it's open
    std::string size = "m";                         // s | m | l
    float x = 1, y = 0.2f;                          // 0..1 of the room there is
    bool sound = true;
    bool operator==(const Setup&) const = default;
  };
  struct Look {
    themes::Colours c;
    std::filesystem::path folder;
    themes::Replay opening;
    bool moves = true;                              // animations are on, and the theme has some
  };

  ReplayDeck();
  ~ReplayDeck();
  void start(HINSTANCE inst, HWND notify, UINT msg);
  void stop();
  void setup(const Setup& s);
  void look(const Look& l);
  // A game is being recorded: from now on the key works. `name`: for the clips' file names.
  void recording(std::shared_ptr<ReplayRing> ring, HWND game, const std::string& id, const std::wstring& name, const std::filesystem::path& clips);
  void recording_over();
  // "Lobby Tapes is active" for a few seconds, as soon as the game is in front. For any game, with or without the replay.
  void hello(HWND game, const std::wstring& title, const std::wstring& text);
  void toggle();                                    // what the key does

  // For the tests and their pictures.
  struct State {
    bool open = false, ready = false, playing = false, slow = false, heard = false;
    int64_t at_ms = 0;                              // 0..kLength
    int64_t shown_ms = -1;                          // the time of the picture on it, on the recording's clock
    int64_t from_ms = 0, to_ms = 0;
    HWND window = nullptr, over = nullptr, tag = nullptr;
    RECT place{};
    int opened = 0;
    double hid_in_ms = 0;                           // from the key to hidden and silent
    bool on_card = false;
  };
  State state() const;
  void run_on(const std::function<void()>& f);      // on its thread, and waits for it

 private:
  struct Impl;
  std::unique_ptr<Impl> p_;
};

}  // namespace gl::ui

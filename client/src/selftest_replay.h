#pragma once
#include <functional>
#include <string>
#include "gl/util.h"

namespace gl {
// Part of the self-test: records a made-up game, and opens, drags, resizes and hides the instant replay on top of it
// while the recording goes on. `check(ok, what, required)`.
void check_replay(const fs::path& where, const std::function<void(bool, const std::string&, bool)>& check);
// Pictures of it over that game: every size, on a few screens, opening in the theme that's worn. False: not on this PC.
bool replay_pictures(const fs::path& out, const std::string& name);
}  // namespace gl

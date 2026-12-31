#pragma once
#include <functional>
#include <string>
#include <vector>
#include "gl/util.h"

namespace gl {

// Where matches live: the recordings folder and, if one was chosen, the archive folder.
// Each match is a folder of its own with a session.json in it.
using MatchFolders = std::vector<fs::path>;

// The folder of every match, newest first. One that is being moved shows up once.
std::vector<fs::path> match_dirs(const MatchFolders& folders);

// Whether both are on the same drive, so moving is only a new name.
bool same_volume(const fs::path& a, const fs::path& b);

// Moves a match into another folder. Between drives it is copied under a temporary name and checked
// first, and only then does the original go, so stopping half-way (or a power cut) loses nothing.
// false: it stayed where it was (*err says why: "cancelled", or in use by the player, no room, ...).
bool move_match(const fs::path& dir, const fs::path& folder, const std::function<bool()>& cancel, std::string* err,
                bool other_drive = false);  // true: do it the long way even on one drive (for the self-test)

// Puts a match in the Recycle Bin. Something in the app may still be letting go of its video, so it
// waits for that, `wait_ms` at most. false: it's still where it was.
bool recycle_match(const fs::path& dir, void* window, int wait_ms = 5000);

// Which programs have a file of this match open, in words: "Lobby Tapes, Discord". Empty if Windows doesn't know.
std::wstring who_has(const fs::path& dir);

// Deletes a match, whatever is still holding on to it. From now on it's gone for the whole app (match_dirs leaves
// it out). Its files go to the Recycle Bin at once if they can. Else true comes back with `later` set, and
// finish_deletes does it. false: nothing changed.
bool delete_match(const fs::path& dir, void* window, bool* later);

// Only the first half of that, for many at once: gone from the app now, finish_deletes takes the files.
bool mark_deleted(const fs::path& dir);

// Tries again for the ones that were still held. Returns how many are left. Also run when the app starts,
// before anything can have opened them.
int finish_deletes(const MatchFolders& folders);

// Cleans up after a move that a power cut or crash broke off.
void finish_moves(const fs::path& recordings, const fs::path& archive);

}  // namespace gl

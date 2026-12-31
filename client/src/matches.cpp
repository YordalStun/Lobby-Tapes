#include "matches.h"
#include <windows.h>
#include <shellapi.h>
#include <restartmanager.h>
#include <algorithm>
#include <map>
#include <mutex>
#include <set>
#include "gl/log.h"
#include "gl/session.h"

namespace gl {
namespace {
// Names nothing else in the app looks at. The match's own name follows.
constexpr const wchar_t* kArriving = L".moving-";   // in the archive: a copy that isn't whole yet
constexpr const wchar_t* kDeleted = L".deleted";   // a note in a match's folder: deleted, but something still had it open
constexpr const wchar_t* kLeaving = L".leaving-";   // in the recordings: its copy is whole, it can go

struct FileMark {
  uint64_t bytes = 0;
  fs::file_time_type at;
  bool operator==(const FileMark&) const = default;
};
using Marks = std::map<std::wstring, FileMark>;

bool marks_of(const fs::path& dir, Marks* out) {
  std::error_code ec;
  out->clear();
  for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
    std::error_code one;
    if (!it->is_regular_file(one)) continue;
    const FileMark m{it->file_size(one), it->last_write_time(one)};
    if (one) return false;
    (*out)[it->path().lexically_relative(dir).wstring()] = m;
  }
  return !ec;
}

std::string last_error() { return std::system_category().message((int)GetLastError()); }

DWORD CALLBACK step(LARGE_INTEGER, LARGE_INTEGER, LARGE_INTEGER, LARGE_INTEGER, DWORD, DWORD, HANDLE, HANDLE, LPVOID p) {
  return (*static_cast<const std::function<bool()>*>(p))() ? PROGRESS_CANCEL : PROGRESS_CONTINUE;
}

// Really on the drive, not just on its way.
bool settle(const fs::path& file) {
  HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  const bool ok = FlushFileBuffers(h);
  CloseHandle(h);
  return ok;
}

// Whether anything has one of these files open: the player, an upload, a clip being cut.
bool in_use(const fs::path& dir, const Marks& files) {
  for (auto& [file, mark] : files) {
    HANDLE h = CreateFileW((dir / file).c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return true;
    CloseHandle(h);
  }
  return false;
}
}  // namespace

std::vector<fs::path> match_dirs(const MatchFolders& folders) {
  std::vector<fs::path> out;
  std::set<std::wstring> seen;
  for (auto& folder : folders) {
    if (folder.empty()) continue;
    std::error_code ec;
    for (auto it = fs::directory_iterator(folder, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
      std::error_code one;
      const auto name = it->path().filename().wstring();
      if (name.starts_with(L".") || !it->is_directory(one) || !fs::exists(it->path() / L"session.json", one) || fs::exists(it->path() / kDeleted, one)) continue;
      if (seen.insert(name).second) out.push_back(it->path());
    }
  }
  std::sort(out.begin(), out.end(), [](auto& a, auto& b) { return a.filename() > b.filename(); });
  return out;
}

bool same_volume(const fs::path& a, const fs::path& b) {
  wchar_t va[MAX_PATH] = L"", vb[MAX_PATH] = L"";
  return GetVolumePathNameW(a.c_str(), va, MAX_PATH) && GetVolumePathNameW(b.c_str(), vb, MAX_PATH) && !_wcsicmp(va, vb);
}

bool move_match(const fs::path& dir, const fs::path& folder, const std::function<bool()>& cancel, std::string* err, bool other_drive) {
  const fs::path name = dir.filename(), to = folder / name;
  std::error_code ec;
  auto no = [&](const std::string& why) { if (err) *err = why; return false; };
  if (fs::exists(to, ec)) return no("there is already one with that name");
  Marks before, copy, now;
  if (!marks_of(dir, &before) || before.empty()) return no("couldn't read it");
  if (in_use(dir, before)) return no("it's being used");
  if (!other_drive && same_volume(dir, folder)) return MoveFileExW(dir.c_str(), to.c_str(), 0) ? true : no(last_error());

  const fs::path half = folder / (kArriving + name.wstring()), going = dir.parent_path() / (kLeaving + name.wstring());
  fs::remove_all(half, ec);
  auto undo = [&](const std::string& why) {
    std::error_code e;
    fs::remove_all(half, e);
    return no(why);
  };
  for (auto& [file, mark] : before) {
    const fs::path f = half / file;
    fs::create_directories(f.parent_path(), ec);
    BOOL stop = FALSE;
    if (!CopyFileExW((dir / file).c_str(), f.c_str(), step, const_cast<std::function<bool()>*>(&cancel), &stop, COPY_FILE_FAIL_IF_EXISTS))
      return undo(GetLastError() == ERROR_REQUEST_ABORTED ? "cancelled" : last_error());
    if (!settle(f)) return undo("the copy couldn't be finished: " + last_error());
  }
  // The copy is whole, and nothing (a new mark, a clip) was added to the match meanwhile.
  if (!marks_of(half, &copy) || copy.size() != before.size() || !load_session(half / L"session.json")) return undo("the copy didn't check out");
  for (auto& [file, mark] : before)
    if (!copy.contains(file) || copy[file].bytes != mark.bytes) return undo("the copy didn't check out");
  if (!marks_of(dir, &now) || now != before) return undo("it changed while it was being copied");
  if (cancel()) return undo("cancelled");
  // Someone may have started watching it meanwhile. Then it stays for now.
  if (in_use(dir, before)) return undo("it's being used");
  if (!MoveFileExW(dir.c_str(), going.c_str(), 0)) return undo(last_error());
  if (!MoveFileExW(half.c_str(), to.c_str(), 0)) {
    const auto why = last_error();
    MoveFileExW(going.c_str(), dir.c_str(), 0);
    return undo(why);
  }
  fs::remove_all(going, ec);
  if (ec) log_warn("storage: {} was moved, but its old folder is still there: {}", narrow(name.wstring()), ec.message());
  return true;
}

bool recycle_match(const fs::path& dir, void* window, int wait_ms) {
  const auto until = GetTickCount64() + (ULONGLONG)std::max(0, wait_ms);
  std::error_code ec;
  for (;;) {
    Marks files;
    const bool busy = marks_of(dir, &files) && in_use(dir, files);
    const bool last = GetTickCount64() >= until;
    if (!busy || last) {  // the last time it's tried anyway: Windows knows best
      std::wstring from = dir.wstring();
      from.push_back(L'\0');  // double-null terminated
      SHFILEOPSTRUCTW op{};
      op.hwnd = static_cast<HWND>(window);
      op.wFunc = FO_DELETE;
      op.pFrom = from.c_str();
      op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;  // whoever asked says what went wrong
      const int r = SHFileOperationW(&op);
      if (r == 0 && !op.fAnyOperationsAborted && !fs::exists(dir, ec)) return true;
      if (last) {
        log_warn("storage: {} couldn't go to the Recycle Bin ({}{})", narrow(dir.filename().wstring()), r, busy ? ", it's in use" : "");
        return false;
      }
    }
    Sleep(50);
  }
}

std::wstring who_has(const fs::path& dir) {
  Marks files;
  if (!marks_of(dir, &files) || files.empty()) return {};
  std::vector<std::wstring> paths;
  for (auto& [file, mark] : files) if (paths.size() < 200) paths.push_back((dir / file).wstring());
  std::vector<LPCWSTR> names;
  for (auto& p : paths) names.push_back(p.c_str());
  DWORD session = 0;
  WCHAR key[CCH_RM_SESSION_KEY + 1] = {};
  if (RmStartSession(&session, 0, key) != ERROR_SUCCESS) return {};
  std::wstring out;
  if (RmRegisterResources(session, (UINT)names.size(), names.data(), 0, nullptr, 0, nullptr) == ERROR_SUCCESS) {
    std::vector<RM_PROCESS_INFO> who(16);
    UINT need = 0, n = (UINT)who.size();
    DWORD why = 0;
    DWORD r = RmGetList(session, &need, &n, who.data(), &why);
    if (r == ERROR_MORE_DATA) {
      who.resize(need + 4);
      n = (UINT)who.size();
      r = RmGetList(session, &need, &n, who.data(), &why);
    }
    if (r == ERROR_SUCCESS)
      for (UINT i = 0; i < n; ++i) {
        const std::wstring name = who[i].Process.dwProcessId == GetCurrentProcessId() ? L"Lobby Tapes" : who[i].strAppName;
        if (!name.empty() && out.find(name) == std::wstring::npos) out += (out.empty() ? L"" : L", ") + name;
      }
  }
  RmEndSession(session);
  return out;
}

bool mark_deleted(const fs::path& dir) {
  return atomic_write(dir / kDeleted, "deleted in Lobby Tapes, its files go when nothing has them open any more\n");
}

bool delete_match(const fs::path& dir, void* window, bool* later) {
  *later = false;
  if (recycle_match(dir, window, 1500)) return true;
  const std::wstring who = who_has(dir);
  log_warn("storage: {} is still open in: {}", narrow(dir.filename().wstring()), who.empty() ? "(Windows doesn't say)" : narrow(who));
  if (!mark_deleted(dir)) return false;
  *later = true;
  return true;
}

int finish_deletes(const MatchFolders& folders) {
  static std::mutex one_at_a_time;
  std::lock_guard lk(one_at_a_time);
  int left = 0;
  for (auto& folder : folders) {
    if (folder.empty()) continue;
    std::vector<fs::path> dirs;
    std::error_code ec;
    for (auto it = fs::directory_iterator(folder, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
      std::error_code one;
      if (it->is_directory(one) && fs::exists(it->path() / kDeleted, one)) dirs.push_back(it->path());
    }
    for (auto& d : dirs) {
      Marks files;
      if (marks_of(d, &files) && in_use(d, files)) { ++left; continue; }
      // Without the note, or someone who puts it back from the Recycle Bin would never see it again.
      fs::remove(d / kDeleted, ec);
      if (recycle_match(d, nullptr, 0)) log_info("storage: {} is in the Recycle Bin now", narrow(d.filename().wstring()));
      else ++left, atomic_write(d / kDeleted, "deleted\n");
    }
  }
  return left;
}

void finish_moves(const fs::path& recordings, const fs::path& archive) {
  std::vector<fs::path> leaving, arriving;
  std::error_code ec;
  auto find = [&](const fs::path& in, const wchar_t* mark, std::vector<fs::path>* out) {
    for (auto it = fs::directory_iterator(in, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
      std::error_code one;
      if (it->is_directory(one) && it->path().filename().wstring().starts_with(mark)) out->push_back(it->path());
    }
  };
  find(recordings, kLeaving, &leaving);
  find(archive, kArriving, &arriving);
  for (auto& p : leaving) {
    const auto name = p.filename().wstring().substr(wcslen(kLeaving));
    std::error_code one;
    if (load_session(archive / name / L"session.json")) fs::remove_all(p, one);
    else if (!fs::exists(recordings / name, one)) MoveFileExW(p.c_str(), (recordings / name).c_str(), 0);  // it never got there
    log_info("storage: put a move of {} right that was broken off", narrow(name));
  }
  for (auto& p : arriving) {
    std::error_code one;
    fs::remove_all(p, one);  // only ever a copy: the original goes after this gets its real name
  }
}

}  // namespace gl

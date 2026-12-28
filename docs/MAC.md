# The Mac app

A port of Lobby Tapes with its own code, in `mac/`. **It never changes how the Windows version works**: no Windows file is changed for it, and
it has its own build (`.github/workflows/mac.yml`). It comes out on major bumps only. `mac/PORT_OF` says which Windows build it goes with.

Needs macOS 13 or newer. Runs on Apple and Intel Macs.

## What's in the first version

| | |
|---|---|
| Recording | A game's window, by itself when you play or by hand with **Record**. H.264 or H.265 on the Mac's own video chip |
| Sound | Full mix, your mic, Discord and the game, each on a track of its own, in the order Windows has them |
| Marks | Control + Option + M, also in a game |
| Look | Forest, Deep Sea and Low performance, with the moving pictures, sounds and the films between pages from Windows |
| First setup | The same walk through the forest, with the same films. **Recommended** or **Custom** |
| Library | Watch, pick a sound track, jump to marks, cut a clip, delete to the Trash |
| Crew | Join, set up, sign in on another computer with the invite, answer "Is this you?", who's online, download and watch |
| Clip editor | A film strip to cut on, and a sound mixer for mic, Discord and game: the clip is saved the way it sounds |
| Sharing | A 720p copy after each game, as on Windows |

**Not yet:** LAN Mode, asking for clips, the Admin pages, multicam, scores and moments from game packs, making old recordings smaller, the PC test
in the setup, the beam of light when you change theme, tiles that fly to their page, updating by itself. An owner who only has a Mac can't reach the Admin pages.

## The same files

A match is a folder with `session.json` and `recording.mp4`, written like Windows does (`common/include/gl/session.h`). Anything in there the Mac
app doesn't know stays as it is. They're in `Movies/Lobby Tapes`.

## Opening it the first time

The app isn't signed by Apple yet, so macOS stops it once: open it, then **System Settings › Privacy & Security › Open Anyway**. After that it asks to
record the screen and to use the microphone. Without the first it can't record; macOS wants the app opened again after switching it on.

To get rid of that: an Apple Developer account (paid, yearly), a "Developer ID Application" certificate, and notarizing. `mac/bundle.sh` signs with
`SIGN_AS` if it's set. Without it, macOS may ask for the permissions again after every new version.

## The films

The themes are in the app. The setup's films aren't: it gets them the first time (about 210 MB, the list is `mac/Resources/media.json`, each checked
against its sha256) and keeps them in `~/Library/Application Support/LobbyTapes/media`. Without internet it says so, and you can set up without them.

## Making it

On a Mac with Xcode: `cd mac && swift test && ./bundle.sh`, the app is in `mac/out`. GitHub does the same after every change in `mac/`, with the
crew part tested against the real server, a real recording of the Chess game, and a picture of every page.

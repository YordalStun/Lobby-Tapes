# The crew server in Docker

The same server as in `SERVER.md`, in a container. It holds the server file of a release as it is, checked against its fingerprint.
For Linux on a normal (x86-64) PC, home server or rented server.

## Start it

1. Get `LobbyTapesServer-…-docker.zip` from the release, unpack it on the machine and open a terminal in that folder.
2. Want the videos on another drive? In `compose.yaml` change `./data:/data` to, for example, `/mnt/big-drive/lobbytapes:/data`.
3. `docker compose up -d`
4. `docker compose exec server gl_server --setup-code` shows the line that makes you the owner. Paste it in Lobby Tapes, under **Crew**.

From there everything is as in `SERVER.md`. Every command there works like this: `docker compose exec server gl_server --status`.

## Good to know

- **It uses the computer's own network** (`network_mode: host`). Leave that: LAN Mode finds PCs with it, and without it the server may take
  every stranger for someone at home, so it wouldn't block those who hammer it. Docker Desktop on Windows and Mac does this
  differently and isn't tested. On Windows, use the normal Windows server.
- **Firewall:** port 8443, TCP and UDP. Another port: `PORT` in `compose.yaml`.
- **One server for each data folder.** Don't let the container and a normal server use the same one at the same time.
- **Everything is in the data folder.** Removing the container loses nothing, removing that folder loses the crew.
- **It doesn't run as root.** Your own folder keeps its owner and the server runs as that user.
- **Updating:** as always the server updates itself, inside its data folder. To stay on this version, switch off **Update by itself** under
  **Crew › Admin › Overview**. A newer image over an older folder is fine: the newest one wins.
- **Moving a crew here:** stop the old server and copy its whole data folder first. See "Backups and moving" in `SERVER.md`.

## For a new release

Nothing to do: the release makes `LobbyTapesServer-…-docker.zip` itself, with its own build and fingerprint in it (`tools/package-docker.sh`).

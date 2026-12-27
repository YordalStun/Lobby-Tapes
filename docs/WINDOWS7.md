# Lobby Tapes server for Windows 7

A one-off for a LAN party. It's the normal server and works with the normal app, so everything in README.txt
counts here too. Only the differences are below.

## What the PC needs

- Windows 7, **64-bit**. Look under Control Panel > System > System type. It can't run on 32-bit Windows, also because
  a recording is often bigger than 32-bit programs can handle. Service Pack 1 is best.
- A big drive formatted as **NTFS**. FAT32 can't hold files over 4 GB. Highest quality is about 11 GB an hour for each person.
- A network cable. Wi-Fi in an old PC is usually too slow for everyone's recordings.

## Start it

1. Unpack the zip into a folder like `C:\LobbyTapesServer`. Not in `Program Files`.
2. Open that folder, hold Shift, right-click an empty spot and choose **Open command window here**. Then type this,
   with your own big drive:

   gl_server.exe --data D:\LobbyTapes

   Use the same `--data` every time: everything about the crew is in that folder.
3. When the firewall asks, tick **Home/Work (private) networks** and allow it. If Windows calls your network "Public",
   change that first under Network and Sharing Center.
4. Paste the line it shows in the app, under Crew > Self-hosted. That PC is now the owner.
5. Switch on Crew > Admin > LAN Mode, and leave the server's window open.

## What's different

- **It doesn't update itself.** A normal new version can't start on Windows 7. If the app updates before or during the party, it
  says that the server is on a different build. Get a new Windows 7 server made if something stops working.
- **Making videos smaller** depends on the H.264 encoder in Windows 7 and is slow on an old PC. LAN Mode doesn't use it.
  Try it with `gl_server.exe --test-encoder`. H.265 won't work without a fast NVIDIA card.
- Windows 7 gets no security updates any more. Keep this server on your own network: don't forward port 8443 to it, and
  switch it off after the party.

## If it doesn't start

Start it from a command window, as above, so that the message stays on the screen. The log is in the `logs` folder inside
the `--data` folder.

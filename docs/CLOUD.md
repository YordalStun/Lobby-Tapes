# The cloud server

The same `gl_server`, set up so that **anyone with the app can start a crew on it**. It's for whoever runs one server for
many crews. For your own crew you want `SERVER.md`.

## Who sees what

- **You, running it:** the names of the crews and how much room each takes. Nothing about the people in them, what they
  play or what they share. The log only has what was done to the server itself.
- **People in a crew:** their own crew. Crews never see each other.
- **Signing in:** there are no user names, passwords or e-mail addresses. Every PC gets a certificate when it joins, and
  that's how the server knows it. For another PC people save a file under **Crew › You**, protected by a PIN, and open it
  there. Five wrong PINs end the file.
- **Videos:** encrypted on their way and on the drive (AES-256, a key of its own for every file). Whoever copies the drive
  or the files can't watch them. On Windows the key only works on the machine it was made on.

What that doesn't cover, so nobody promises more than it does: the server has to open a video to make it smaller, so
someone with full control of the machine while it runs could get at videos. The name people choose for their crew to see, and which game
and when, are in the server's database, because their crew sees those. Nobody shows them to you, but they aren't encrypted there.

## Set it up (Windows, next to your own crew's server)

Each server needs a folder of its own for the program, because each updates itself, and one for its data. Here `D:` is the
big drive. Don't use `Program Files`.

1. Unpack `LobbyTapesServer-…-win64.zip` twice: into `C:\LobbyTapes\mine` and `C:\LobbyTapes\cloud`.
2. Make the cloud a server for everyone. Use a name you own instead of a number, then you can move it later without
   an update of the app:

   ```
   C:\LobbyTapes\cloud\gl_server.exe --open-to-everyone --address cloud.example.com:31862 --port 31862 --data D:\cloud
   ```

   It prints one line, `cloud.example.com:31862/ABCDEFGHIJKLMNOPQRST`. That isn't a secret: it goes into the app
   (`kCloudServer` in `common/include/gl/invite.h`) and the app then only talks to a server that can prove it's this one.
3. Let both through the firewall, in PowerShell as administrator:

   ```
   New-NetFirewallRule -DisplayName "Lobby Tapes" -Direction Inbound -Protocol TCP -LocalPort 27418,31862 -Action Allow
   ```

4. Start both at startup: Task Scheduler › Create Task › trigger **At startup**, tick **Run whether user is logged on or not**
   and **Restart if the task fails**. The actions:

   ```
   C:\LobbyTapes\mine\gl_server.exe --port 27418 --data D:\mine
   C:\LobbyTapes\cloud\gl_server.exe --port 31862 --data D:\cloud
   ```

Before the line is in the app you can try the cloud yourself: paste that line in **Crew**, where an invite goes.

## First: how does the rented server hold back?

The cores of a cheap server are shared with other customers. Before anybody uses it, let it work for a day:

```
C:\LobbyTapes\cloud\gl_server.exe --load-test 24 --data D:\cloud
```

Leave the window open; closing the remote desktop window is fine, signing out isn't. Ask the provider first whether a day of
full load is allowed. Don't run anything else meanwhile. Ctrl+C ends it early and keeps what it knows. At the end it says, and
shows in `D:\cloud\load-test\report.html`:

- whether it slows down after working hard, after how long, how much, and how long it needs to come back
- whether its cores are whole cores, and whether there's a limit on all of them together
- whether the host takes the processor away in the middle of work
- whether it's slower at some times of the day
- how much it can do all day without being held back, and how many hours of games that is in a night

**Which format?** A rented server has no graphics card. **AV1** works on any, and makes the smallest files, but takes the
longest. **H.264** is quicker and uses Windows' own encoder, which Windows Server leaves out until you add it (PowerShell as
administrator, then restart the server):

```
Install-WindowsFeature Server-Media-Foundation
```

Do that before the load test, so it can measure both.

## The panel

On the server, while it runs:

```
C:\LobbyTapes\cloud\gl_server.exe --panel --data D:\cloud
```

Open the link it prints in a browser **on that machine**. The panel isn't on the internet, and the link has its key.

| Page | For |
|---|---|
| Overview | Room used, traffic, the machine, warnings |
| Crews | Each crew's room. Give one more or less, pause it, delete its videos, remove it, choose its encoding |
| Space | The total, the room for each crew, how long videos stay, how many crews and people |
| Encoding | Making videos smaller: for everyone, when, and how. One crew can have its own format or none |
| Server | New crews welcome or not, address, speed, updates |
| Log | What was changed on the server |

It starts with 55 GB in total, 20 GB for each crew, 5 people in a crew and 200 crews. **Set the total first**, and leave
some of the drive free: 800 GB of a 1 TB drive, if your own crew's server is on it too.

## What keeps strangers in check

- 3 new crews a day from one address, and a limit for everybody together.
- A crew's videos only ever push out that crew's own. The total stops uploads before the drive is full.
- Addresses that keep knocking are blocked, like on every Lobby Tapes server.
- No Admin pages and no LAN Mode, for anyone, over the network.
- People leave by themselves under **Crew › You**, and everything they shared is deleted. The last one out closes the crew.

Someone lost their only PC and never saved a file? The leader of their crew can connect a new one. If they were the
leader and alone, they start a new crew: there's nothing that could prove who they are, and you can't see it either.

## Backups and moving

On Windows the videos can't be opened on another machine. Moving means: stop it, copy the data folder, and start once on the
new machine with `--new-media-key` added. Crews and people stay, the videos shared in the last days are gone from the server.
Recordings on people's own PCs aren't touched.

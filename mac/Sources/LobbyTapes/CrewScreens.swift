import AVKit
import LobbyCore
import SwiftUI

struct JoinView: View {
  @EnvironmentObject var m: Model
  @State var line = ""
  @State var name = ""
  @State var user = ""
  @State var password = ""
  @State var crewName = ""
  @State var door: Crew.Door?
  @State var info: Crew.Info?
  @State var again = false
  @State var busy = false
  @State var error = ""
  @State var ticket: Crew.Ticket?
  @State var waiting: Task<Void, Never>?

  var body: some View {
    ScrollView {
      VStack(alignment: .leading, spacing: 14) {
        if let t = ticket { wait(t) } else if let i = info { form(i) } else { paste }
        if !error.isEmpty { Text(error).foregroundStyle(gold) }
      }.frame(maxWidth: 560, alignment: .leading).padding(32)
    }.onDisappear { waiting?.cancel() }
  }

  var paste: some View {
    Group {
      Text("Connect with your crew").font(.largeTitle.bold())
      Text("Paste the line your friend sent you. It looks like friends.example.net/K7QF-9TMB-X4/\u{2026}").foregroundStyle(.secondary)
      Card { HStack { TextField("Paste the line here", text: $line).textFieldStyle(.roundedBorder).onSubmit(look); Button(busy ? "Checking\u{2026}" : "Continue", action: look).buttonStyle(.borderedProminent).disabled(busy) } }
    }
  }
  func form(_ i: Crew.Info) -> some View {
    let device = i.kind == "device", owner = i.kind == "setup"
    let head: String = device ? "Welcome back, \(i.name)" : again ? "Sign in to \(i.crew)" : owner ? "Set up your crew" : "Join \(i.crew)"
    let go: String = busy ? "One moment\u{2026}" : device || again ? "Sign in" : owner ? "Create the crew" : "Join"
    let who: String = i.members.joined(separator: ", ") + (i.members.count == 1 ? " is in already." : " are in already.")
    let server: String = door?.invite.address ?? "the crew's server"
    return Group {
      Button { info = nil; again = false; error = "" } label: { Label("Back", systemImage: "chevron.left") }.buttonStyle(.plain).foregroundStyle(cyan)
      Text(head).font(.largeTitle.bold())
      if !device && !again && !i.members.isEmpty { Text(who).foregroundStyle(.secondary) }
      Card {
        VStack(alignment: .leading, spacing: 10) {
          if owner && i.crew.isEmpty { TextField("Crew name", text: $crewName) }
          if !device && !again { TextField("Your name, as the crew sees it", text: $name) }
          if !device { TextField(again ? "User name, or the name your crew sees" : "User name, for signing in", text: $user) }
          SecureField(device || again ? "Your password" : "Password, at least 8 characters", text: $password).onSubmit { send(i) }
          Button(go) { send(i) }.buttonStyle(.borderedProminent).disabled(busy)
        }.textFieldStyle(.roundedBorder)
      }
      if i.kind == "crew" && !again { HStack { Text("In this crew already?").foregroundStyle(.secondary); Button("Sign in") { again = true; error = "" }.buttonStyle(.link) } }
      Text("Your password only goes to \(server), over a secure connection, and is kept in your keychain.").font(.caption).foregroundStyle(.secondary)
    }
  }
  func wait(_ t: Crew.Ticket) -> some View {
    Group {
      Text("Now say yes on your other computer").font(.largeTitle.bold())
      Text("Open Lobby Tapes, Crew on one that's in already. It asks if this is you, and shows the same number.").foregroundStyle(.secondary)
      Card { VStack(alignment: .leading) { Text(t.check).font(.system(size: 44, weight: .bold, design: .rounded)).foregroundStyle(cyan); Text("Waiting for your yes\u{2026}").foregroundStyle(.secondary) } }
      Button("Cancel") { waiting?.cancel(); ticket = nil }
    }
  }

  func run(_ work: @escaping () async throws -> Void) {
    busy = true
    error = ""
    Task { do { try await work() } catch { self.error = error.localizedDescription }; busy = false }
  }
  func look() {
    run {
      let d = Crew.Door(try Invite(pasted: line)), i = try await d.look()
      door = d
      info = i
      again = i.kind == "crew" && i.seatsLeft <= 0  // no room for anyone new, but you may be in already
    }
  }
  func send(_ i: Crew.Info) {
    guard let door else { return }
    if again {
      return run {
        let t = try await door.again(username: user.trimmingCharacters(in: .whitespaces), password: password, computer: Host.current().localizedName ?? "a Mac")
        ticket = t
        waiting = Task {
          while !Task.isCancelled {
            try? await Task.sleep(nanoseconds: 4_000_000_000)
            if Task.isCancelled { return }
            do { if try await door.answered(t, password: password, into: m.crew) { await m.beat(); return } }
            catch is URLError { continue }  // the line dropped for a moment
            catch { self.error = error.localizedDescription; ticket = nil; return }
          }
        }
      }
    }
    let u = user.trimmingCharacters(in: .whitespaces)
    if i.kind != "device" {
      if !Invite.validUsername(u) { error = "User names are 2 to 32 letters, numbers, dots or dashes, without spaces."; return }
      if password.count < 8 { error = "Use a password of at least 8 characters."; return }
    }
    run { try await door.join(username: u, name: name.isEmpty ? u : name, password: password, crewName: crewName, into: m.crew); await m.beat() }
  }
}

struct CrewView: View {
  @EnvironmentObject var m: Model
  @State var watching: URL?
  var body: some View {
    if let w = watching {
      VStack(alignment: .leading) {
        Button { watching = nil } label: { Label("Crew", systemImage: "chevron.left") }.buttonStyle(.plain).foregroundStyle(cyan)
        VideoPlayer(player: AVPlayer(url: w)).clipShape(RoundedRectangle(cornerRadius: 12))
      }.padding(20)
    } else { list }
  }
  var list: some View {
    ScrollView {
      VStack(alignment: .leading, spacing: 14) {
        ForEach(m.page.arrivals) { a in
          Card {
            HStack {
              VStack(alignment: .leading, spacing: 3) {
                Text("Is this you, on \(a.computer.isEmpty ? "a new computer" : a.computer)?").font(.headline)
                Text("It should show the number \(a.check). Only say yes if it does.")
              }
              Spacer()
              Button("No") { Task { await m.answer(a, yes: false) } }
              Button("Yes, it's me") { Task { await m.answer(a, yes: true) } }.buttonStyle(.borderedProminent)
            }
          }
        }
        if !m.crewError.isEmpty { Card { Text("Can't reach the crew right now: \(m.crewError)").foregroundStyle(gold) } }
        Text(m.page.crew.isEmpty ? "Crew" : m.page.crew).font(.largeTitle.bold())
        if !m.page.invite.isEmpty {
          Card { HStack { Text("Invite a friend").font(.headline); Spacer(); Button("Copy invite") { NSPasteboard.general.clearContents(); NSPasteboard.general.setString(m.page.invite, forType: .string); m.say("Invite copied") } } }
        }
        LazyVGrid(columns: [GridItem(.adaptive(minimum: 230), spacing: 12)], spacing: 12) {
          ForEach(m.page.members) { p in
            Card {
              HStack {
                Circle().fill(p.state == "in_game" ? Color.green : p.state == "offline" ? Color.gray : cyan).frame(width: 10, height: 10)
                VStack(alignment: .leading) {
                  Text(p.name + (p.id == m.page.me ? " (you)" : "")).font(.headline)
                  Text(p.state == "in_game" ? "Playing \(p.game)" : p.state == "queue" ? "In the game's menus" : p.state == "offline" ? "Offline" : "Online").font(.callout).foregroundStyle(.secondary)
                }
              }
            }
          }
        }
        Text("Shared with the crew").font(.title3.bold())
        let videos = m.page.videos.filter { $0.owner != m.page.me }
        if videos.isEmpty { Text("When a friend finishes a game, their view lands here.").foregroundStyle(.secondary) }
        ForEach(videos) { v in
          Card {
            HStack {
              VStack(alignment: .leading) {
                Text("\(v.ownerName) \u{00B7} \(v.title.isEmpty ? v.game : v.title)").font(.headline)
                Text("\(Clock.date(v.startUtc)?.formatted(date: .abbreviated, time: .shortened) ?? "") \u{00B7} \(length(v.durationMs)) \u{00B7} \(ByteCountFormatter.string(fromByteCount: Int64(v.bytes), countStyle: .file))").font(.callout).foregroundStyle(.secondary)
              }
              Spacer()
              if let p = m.progress[v.id] { ProgressView(value: p).frame(width: 120) }
              else if m.has(v) { Button("Watch") { watching = m.cached(v) }.buttonStyle(.borderedProminent) }
              else { Button("Download") { Task { await m.get(v) } } }
            }
          }
        }
        Toggle("Share my games with the crew: a small copy after each one", isOn: $m.share)
        Button("Disconnect this Mac from the crew", role: .destructive) { m.leave() }
      }.padding(24)
    }
  }
}

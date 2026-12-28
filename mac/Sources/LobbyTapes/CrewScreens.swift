import AVKit
import LobbyCore
import SwiftUI

struct JoinView: View {
  @EnvironmentObject var m: Model
  var inHut = false                 // the first setup, by the fire
  var later: () -> Void = {}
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
        if inHut && ticket == nil && info == nil { Button("I don't have one yet") { later() }.buttonStyle(Link()).frame(maxWidth: .infinity) }
      }.frame(maxWidth: 560, alignment: .leading).padding(inHut ? 12 : 32).padding(.top, inHut ? 150 : 0)
    }.scrollIndicators(.hidden).onDisappear { waiting?.cancel() }
  }

  var paste: some View {
    Group {
      Text(inHut ? "Got an invite?" : "Connect with your crew").font(.system(size: inHut ? 44 : 28, weight: .bold))
      Text(inHut ? "A friend in the crew can send you one." : "Paste the line your friend sent you. It looks like friends.example.net/K7QF-9TMB-X4/\u{2026}").foregroundStyle(inHut ? ink : muted)
      if inHut {
        TextField("Paste the line here", text: $line).textFieldStyle(.plain).font(.system(size: 17)).padding(.horizontal, 18).frame(height: 58)
          .background(SetupView.box, in: RoundedRectangle(cornerRadius: 14)).overlay(RoundedRectangle(cornerRadius: 14).strokeBorder(SetupView.cyan.opacity(0.7), lineWidth: 1.5)).onSubmit(look)
        HStack { Big(busy ? "Checking\u{2026}" : "Next") { if !busy { look() } }; Spacer() }
      } else {
        Card { HStack { TextField("Paste the line here", text: $line).field().onSubmit(look); Button(busy ? "Checking\u{2026}" : "Continue", action: look).buttonStyle(.mainPill).disabled(busy) } }
      }
    }
  }
  func form(_ i: Crew.Info) -> some View {
    let device = i.kind == "device", owner = i.kind == "setup"
    let head: String = device ? "Welcome back, \(i.name)" : again ? "Sign in to \(i.crew)" : owner ? "Set up your crew" : "Join \(i.crew)"
    let go: String = busy ? "One moment\u{2026}" : device || again ? "Sign in" : owner ? "Create the crew" : "Join"
    let who: String = i.members.joined(separator: ", ") + (i.members.count == 1 ? " is in already." : " are in already.")
    let server: String = door?.invite.address ?? "the crew's server"
    return Group {
      Button("\u{2039}  Back") { info = nil; again = false; error = "" }.buttonStyle(Link())
      Text(head).font(.largeTitle.bold())
      if !device && !again && !i.members.isEmpty { Text(who).foregroundStyle(muted) }
      Card {
        VStack(alignment: .leading, spacing: 10) {
          if owner && i.crew.isEmpty { TextField("Crew name", text: $crewName).field() }
          if !device && !again { TextField("Your name, as the crew sees it", text: $name).field() }
          if !device { TextField(again ? "User name, or the name your crew sees" : "User name, for signing in", text: $user).field() }
          SecureField(device || again ? "Your password" : "Password, at least 8 characters", text: $password).field().onSubmit { send(i) }
          Button(go) { send(i) }.buttonStyle(.mainPill).disabled(busy)
        }
      }
      if i.kind == "crew" && !again { HStack { Text("In this crew already?").foregroundStyle(muted); Button("Sign in") { again = true; error = "" }.buttonStyle(Link()) } }
      Text("Your password only goes to \(server), over a secure connection, and is kept in your keychain.").font(.caption).foregroundStyle(muted)
    }
  }
  func wait(_ t: Crew.Ticket) -> some View {
    Group {
      Text("Now say yes on your other computer").font(.largeTitle.bold())
      Text("Open Lobby Tapes, Crew on one that's in already. It asks if this is you, and shows the same number.").foregroundStyle(muted)
      Card { VStack(alignment: .leading) { Text(t.check).font(.system(size: 44, weight: .bold, design: .rounded)).foregroundStyle(accent); Text("Waiting for your yes\u{2026}").foregroundStyle(muted) } }
      Button("Cancel") { waiting?.cancel(); ticket = nil }.buttonStyle(.pill)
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

struct CrewPage: View {
  @EnvironmentObject var m: Model
  @State var film: AVPlayer?
  func close() { film?.pause(); film = nil; m.watching = false }
  var body: some View {
    if let f = film {
      VStack(alignment: .leading, spacing: 14) {
        Button("\u{2039}  Crew") { close() }.buttonStyle(Link())
        VideoPlayer(player: f).clipShape(RoundedRectangle(cornerRadius: 14)).shadow(color: .black.opacity(0.45), radius: 22, y: 10)
      }.padding(24).onDisappear { close() }
    } else { list }
  }
  var list: some View {
    ScrollView {
      VStack(alignment: .leading, spacing: 16) {
        ForEach(m.page.arrivals) { a in
          Card(edge: gold) {
            HStack(spacing: 10) {
              VStack(alignment: .leading, spacing: 4) {
                Text("Is this you, on \(a.computer.isEmpty ? "a new computer" : a.computer)?").font(.system(size: 16, weight: .semibold))
                Text("It should show the number \(a.check). Only say yes if it does.").font(.system(size: 13.5))
              }
              Spacer()
              Button("No") { Task { await m.answer(a, yes: false) } }.buttonStyle(.pill)
              Button("Yes, it's me") { Task { await m.answer(a, yes: true) } }.buttonStyle(.mainPill)
            }
          }
        }
        if !m.crewError.isEmpty { Card(edge: gold) { Text("Can't reach the crew right now: \(m.crewError)") } }
        VStack(alignment: .leading, spacing: 3) {
          Text(m.page.crew.isEmpty ? "Crew" : m.page.crew).font(.system(size: 28, weight: .bold))
          Text("\(m.page.members.filter { $0.state != "offline" }.count) of \(m.page.members.count) online \u{00B7} you're \(m.page.name)").foregroundStyle(muted)
        }
        if !m.page.invite.isEmpty {
          Card(edge: accent) {
            HStack {
              VStack(alignment: .leading, spacing: 3) { Text("Invite a friend").font(.system(size: 15, weight: .semibold)); Text(m.page.invite).font(.system(size: 12.5)).foregroundStyle(muted).lineLimit(1) }
              Spacer()
              Button("Copy invite") { NSPasteboard.general.clearContents(); NSPasteboard.general.setString(m.page.invite, forType: .string); m.say("Invite copied. Send it to your friend.") }.buttonStyle(.pill)
            }
          }
        }
        Text("Who's around").font(.system(size: 17, weight: .semibold)).padding(.top, 6)
        LazyVGrid(columns: [GridItem(.adaptive(minimum: 270), spacing: 14)], spacing: 14) { ForEach(sorted) { Friend(p: $0, me: $0.id == m.page.me) } }
        Text("Shared with the crew").font(.system(size: 17, weight: .semibold)).padding(.top, 6)
        let videos = m.page.videos.filter { $0.owner != m.page.me }
        if videos.isEmpty { Card { Text("When a friend finishes a game, a small copy of their view lands here.").foregroundStyle(muted) } }
        ForEach(videos) { v in
          Card {
            HStack(spacing: 14) {
              Face(name: v.ownerName, size: 42)
              VStack(alignment: .leading, spacing: 3) {
                Text("\(v.ownerName) \u{00B7} \(v.title.isEmpty ? v.game : v.title)").font(.system(size: 15, weight: .semibold))
                Text("\(when(Clock.date(v.startUtc))) \u{00B7} \(length(v.durationMs)) \u{00B7} \(ByteCountFormatter.string(fromByteCount: Int64(v.bytes), countStyle: .file))").font(.system(size: 12.5)).foregroundStyle(muted)
              }
              Spacer()
              if let p = m.progress[v.id] { ProgressView(value: p).tint(accent).frame(width: 130) }
              else if m.has(v) { Button { let f = AVPlayer(url: m.cached(v)); film = f; m.watching = true; f.play() } label: { Text("\(Image(systemName: "play.fill"))  Watch") }.buttonStyle(.mainPill) }
              else { Button("Download") { Task { await m.get(v) } }.buttonStyle(.pill) }
            }
          }
        }
        Card {
          Toggle(isOn: $m.share) { VStack(alignment: .leading, spacing: 3) { Text("Share my games with the crew").font(.system(size: 15, weight: .medium)); Text("A small 720p copy after each game.").font(.system(size: 12.5)).foregroundStyle(muted) } }.toggleStyle(Switch())
        }
        Button("Disconnect this Mac from the crew") { m.leave() }.buttonStyle(.dangerPill)
      }.padding(28).frame(maxWidth: 1080, alignment: .leading).frame(maxWidth: .infinity)
    }
  }
  var sorted: [Crew.Member] {
    let rank = ["in_game": 0, "queue": 1, "idle": 2]
    return m.page.members.sorted { (rank[$0.state] ?? 3, $0.name) < (rank[$1.state] ?? 3, $1.name) }
  }
}

struct Face: View {
  let name: String, size: CGFloat
  static let pairs = [("#a855f7", "#f472b6"), ("#22c55e", "#22d3ee"), ("#f472b6", "#f59e0b"), ("#3b82f6", "#22d3ee"), ("#a855f7", "#fb7185")]
  var body: some View {
    let p = Face.pairs[Int(name.unicodeScalars.first?.value ?? 0) % Face.pairs.count]
    Circle().fill(LinearGradient(colors: [Color(hex: p.0), Color(hex: p.1)], startPoint: .topLeading, endPoint: .bottomTrailing)).frame(width: size, height: size)
      .overlay(Text(name.prefix(1).uppercased()).font(.system(size: size * 0.42, weight: .bold)).foregroundStyle(.black.opacity(0.75)))
  }
}
struct Friend: View {
  let p: Crew.Member, me: Bool
  var dot: Color { p.state == "in_game" ? Color(hex: "#22c55e") : p.state == "queue" ? gold : p.state == "offline" ? .gray : accent }
  var body: some View {
    Card {
      HStack(spacing: 14) {
        Face(name: p.name, size: 46).overlay(alignment: .bottomTrailing) { Circle().fill(dot).frame(width: 12, height: 12).overlay(Circle().strokeBorder(panel, lineWidth: 2)) }.opacity(p.state == "offline" ? 0.55 : 1)
        VStack(alignment: .leading, spacing: 3) {
          Text(p.name + (me ? "  (you)" : "")).font(.system(size: 15, weight: .semibold)).foregroundStyle(p.state == "offline" ? muted : ink)
          Text(p.state == "in_game" ? "Playing \(p.game)" : p.state == "queue" ? "In the game's menus" : p.state == "offline" ? "Offline" : "Online").font(.system(size: 13)).foregroundStyle(p.state == "in_game" ? Color(hex: "#22c55e") : muted)
        }
      }
    }
  }
}

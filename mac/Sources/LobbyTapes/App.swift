import AVKit
import LobbyCore
import LobbyRecorder
import SwiftUI

@main
struct LobbyTapesApp: App {
  @StateObject var model = Model.shared
  @NSApplicationDelegateAdaptor(Delegate.self) var delegate
  var body: some Scene {
    Window("Lobby Tapes", id: "main") {
      MainView().environmentObject(model).environmentObject(model.nav).frame(minWidth: 980, minHeight: 660).preferredColorScheme(.dark)
    }.windowStyle(.hiddenTitleBar).defaultSize(width: 1180, height: 800)
    MenuBarExtra {
      if model.recording != nil {
        Button("Mark this moment") { model.mark() }
        Button("Stop recording") { Task { await model.stop(byHand: true) } }
      } else { Text(model.auto ? "Watching for games" : "Auto-recording is off") }
      Toggle("Record games by itself", isOn: $model.auto)
      Divider()
      Button("Quit Lobby Tapes") { NSApp.terminate(nil) }
    } label: { Image(systemName: model.recording != nil ? "record.circle.fill" : "recordingtape") }
  }
}

final class Delegate: NSObject, NSApplicationDelegate {
  func applicationDidFinishLaunching(_ n: Notification) { Task { @MainActor in Model.shared.start() } }
  func applicationDidBecomeActive(_ n: Notification) { Task { @MainActor in Look.shared.active = true; Look.shared.ambience.settle() } }
  func applicationDidResignActive(_ n: Notification) { Task { @MainActor in if !Demo.on { Look.shared.active = false; Look.shared.ambience.settle() } } }
  func applicationShouldTerminateAfterLastWindowClosed(_ a: NSApplication) -> Bool { false }  // it goes on in the menu bar
  func applicationShouldTerminate(_ a: NSApplication) -> NSApplication.TerminateReply {
    Task { @MainActor in
      await Model.shared.stop()  // the file is finished first
      if Model.shared.joined && !Demo.on { try? await Model.shared.crew.here(state: "offline") }
      a.reply(toApplicationShouldTerminate: true)
    }
    return .terminateLater
  }
}

struct MainView: View {
  @EnvironmentObject var m: Model
  @EnvironmentObject var nav: Nav
  @ObservedObject var look = Look.shared
  @State var opening = ProcessInfo.processInfo.environment["LT_NO_SPLASH"] == nil

  var body: some View {
    ZStack(alignment: .top) {
      Backdrop(place: nav.at.place, quiet: m.recording != nil || m.watching || m.settingUp)
      PageHost(nav: nav) { AnyView(Page(at: nav.at).environmentObject(m).environmentObject(nav).id(look.theme.id)) }.ignoresSafeArea()
      WayHost(player: nav.way).ignoresSafeArea().opacity(nav.travelling ? 1 : 0).allowsHitTesting(nav.travelling).onTapGesture { nav.way.cut() }  // a click ends it at once
      Header()
      if !m.note.isEmpty {
        VStack { Spacer(); Text(m.note).font(.system(size: 14)).padding(.horizontal, 20).padding(.vertical, 11).background(panel2.opacity(0.97), in: Capsule()).overlay(Capsule().strokeBorder(accent.opacity(0.5))).padding(24) }
          .transition(.move(edge: .bottom).combined(with: .opacity))
      }
      if m.settingUp { SetupView().environmentObject(m).transition(.opacity).zIndex(5) }
      else if opening { Opening { withAnimation(.easeOut(duration: 0.8)) { opening = false } } }
    }
    .onChange(of: m.settingUp) { if $0 == false { opening = false } }  // it came out of the light, or the fire
    .foregroundStyle(ink).tint(accent).background(night).animation(.spring(response: 0.35), value: m.note)
    .onAppear { nav.make = { AnyView(Page(at: $0).environmentObject(m).environmentObject(nav).foregroundStyle(ink).environment(\.colorScheme, .dark)) } }
    .onChange(of: m.recording != nil || m.watching) { look.ambience.quiet = $0 }
  }
}

/// A tape drops onto the forest floor.
struct Opening: View {
  let done: () -> Void
  @State var film = AVPlayer(url: Look.resource("splash.mp4"))
  @State var shown = false
  var body: some View {
    ZStack {
      Color(hex: "#0a100b").ignoresSafeArea()
      PlayerView(player: film, fill: true).ignoresSafeArea().opacity(shown ? 1 : 0)
    }.onTapGesture(perform: done).onAppear {
      film.isMuted = true
      film.play()
      withAnimation(.easeOut(duration: 0.25)) { shown = true }
      Look.shared.ambience.go(.library)
      DispatchQueue.main.asyncAfter(deadline: .now() + 2.3, execute: done)
    }
  }
}

final class LayerView: NSView {
  let film = AVPlayerLayer()
  override init(frame: NSRect) { super.init(frame: frame); wantsLayer = true; layer?.addSublayer(film) }
  required init?(coder: NSCoder) { nil }
  override func layout() { super.layout(); CATransaction.begin(); CATransaction.setDisableActions(true); film.frame = bounds; CATransaction.commit() }
  override func hitTest(_ p: NSPoint) -> NSView? { nil }
}
struct PlayerView: NSViewRepresentable {
  let player: AVPlayer
  var fill = false
  func makeNSView(context: Context) -> LayerView { let v = LayerView(); v.film.player = player; v.film.videoGravity = fill ? .resizeAspectFill : .resizeAspect; return v }
  func updateNSView(_ v: LayerView, context: Context) { if v.film.player !== player { v.film.player = player } }
}

struct Header: View {
  @EnvironmentObject var m: Model
  @EnvironmentObject var nav: Nav
  static let height: CGFloat = 92
  var online: Int { m.page.members.filter { $0.state != "offline" && $0.id != m.page.me }.count }
  var body: some View {
    HStack(spacing: 10) {
      Button { nav.go(.init()) } label: {
        HStack(spacing: 11) {
          Image(nsImage: NSImage(contentsOf: Look.resource("tape.png")) ?? NSImage()).resizable().scaledToFit().frame(height: 38)
          VStack(alignment: .leading, spacing: 1) {
            Image(nsImage: NSImage(contentsOf: Look.resource("name.png")) ?? NSImage()).resizable().scaledToFit().frame(height: 25)
            Text("Mac \(Model.version), goes with build \(Crew.build)").font(.system(size: 11.5)).foregroundStyle(muted)
          }
        }
      }.buttonStyle(.plain)
      Spacer()
      if let r = m.recording {
        TimelineView(.periodic(from: .now, by: 1)) { _ in
          HStack(spacing: 8) { Circle().fill(.red).frame(width: 9, height: 9).shadow(color: .red, radius: 5); Text("\(r.session.gameName)  \(length(r.elapsedMs))").font(.system(size: 13, weight: .semibold)) }
        }
        Button("Mark") { m.mark() }.buttonStyle(.pill)
        Button("Stop") { Task { await m.stop(byHand: true) } }.buttonStyle(.dangerPill)
      } else {
        VStack(alignment: .trailing, spacing: 2) {
          Text(m.auto ? "Watching for games" : "Auto-recording is off").font(.system(size: 13))
          if m.joined { Text(m.crewError.isEmpty ? "Crew: \(m.page.crew)" : "Crew: out of reach").font(.system(size: 11.5)).foregroundStyle(muted) }
        }.padding(.trailing, 6)
        RecordMenu()
      }
      Button { nav.toggle(.crew) } label: { nav.at.place == .crew ? Text("\(Image(systemName: "xmark"))  Close crew") : Text(online > 0 ? "Crew  \u{2022} \(online)" : "Crew") }.buttonStyle(.pill)
      Button { nav.toggle(.settings) } label: { nav.at.place == .settings ? Text("\(Image(systemName: "xmark"))  Close settings") : Text("\(Image(systemName: "gearshape"))  Settings") }.buttonStyle(.pill)
    }
    .padding(.horizontal, 26).padding(.top, 24).frame(height: Header.height)
    .background { night.opacity(0.55).overlay(alignment: .bottom) { Rectangle().fill(.white.opacity(0.07)).frame(height: 1) }.ignoresSafeArea() }
    .ignoresSafeArea()
  }
}

struct RecordMenu: View {
  @EnvironmentObject var m: Model
  @State var open = false
  var body: some View {
    Button { open = true } label: { Text("\(Image(systemName: "record.circle"))  Record") }.buttonStyle(.pill).disabled(!m.allowed)
      .popover(isPresented: $open, arrowEdge: .bottom) {
        VStack(alignment: .leading, spacing: 4) {
          Text("Record which app?").font(.headline).padding(.bottom, 4)
          ForEach(NSWorkspace.shared.runningApplications.filter { $0.activationPolicy == .regular && $0 != .current }, id: \.processIdentifier) { a in
            Button { open = false; Task { await m.record(a) } } label: {
              HStack { if let i = a.icon { Image(nsImage: i).resizable().frame(width: 22, height: 22) }; Text(a.localizedName ?? "?"); Spacer() }.frame(width: 220).contentShape(Rectangle())
            }.buttonStyle(.plain).padding(.vertical, 3)
          }
        }.padding(16)
      }
  }
}

struct Permission: View {
  var body: some View {
    Card(edge: gold) {
      HStack {
        VStack(alignment: .leading, spacing: 3) {
          Text("Lobby Tapes can't record yet").font(.system(size: 15, weight: .semibold))
          Text("Your Mac asks first. Switch Lobby Tapes on under Screen Recording, then open it again.").font(.system(size: 13)).foregroundStyle(muted)
        }
        Spacer()
        Button("Open System Settings") {
          ScreenRecorder.ask()
          NSWorkspace.shared.open(URL(string: "x-apple.systempreferences:com.apple.preference.security?Privacy_ScreenCapture")!)
        }.buttonStyle(.mainPill)
      }
    }
  }
}

struct Page: View {
  @EnvironmentObject var m: Model
  let at: Nav.Spot
  var body: some View {
    Group {
      switch at.place {
      case .library: HomePage()
      case .game: GamePage(id: at.game)
      case .match: if let s = m.matches.first(where: { $0.id == at.match }) { MatchPage(s: s) } else { HomePage() }
      case .crew: if m.joined || Demo.on { CrewPage() } else { JoinView() }
      case .settings: SettingsPage()
      }
    }.padding(.top, Header.height).frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .top).foregroundStyle(ink)
  }
}

// ---- your games

struct HomePage: View {
  @EnvironmentObject var m: Model
  @EnvironmentObject var nav: Nav
  var body: some View {
    ScrollView {
      VStack(alignment: .leading, spacing: 18) {
        if !m.allowed { Permission() }
        if m.matches.isEmpty {
          VStack(spacing: 10) {
            Text("Nothing recorded yet").font(.system(size: 28, weight: .bold))
            Text("Start a game and it's recorded by itself, or pick an app under Record.").foregroundStyle(muted)
          }.frame(maxWidth: .infinity).padding(.top, 150)
        } else {
          Text("Your games").font(.system(size: 24, weight: .bold))
          LazyVGrid(columns: [GridItem(.adaptive(minimum: 340, maximum: 620), spacing: 18)], spacing: 18) {
            ForEach(m.games) { g in
              Button { nav.go(.init(place: .game, game: g.id)) } label: {
                ZStack(alignment: .bottomLeading) {
                  Shot(s: g.matches[0])
                  LinearGradient(stops: [.init(color: .clear, location: 0.25), .init(color: night.opacity(0.92), location: 0.95)], startPoint: .top, endPoint: .bottom)
                  VStack(alignment: .leading, spacing: 3) {
                    Text(g.name).font(.system(size: 21, weight: .bold))
                    Text(g.matches.count == 1 ? "1 recording" : "\(g.matches.count) recordings").font(.system(size: 13.5))
                    Text("\(played(g.ms)) played \u{00B7} last \(when(g.matches[0].started))").font(.system(size: 12.5)).foregroundStyle(muted)
                  }.padding(20)
                }.aspectRatio(1.55, contentMode: .fit).clipShape(RoundedRectangle(cornerRadius: 16)).contentShape(RoundedRectangle(cornerRadius: 16))
              }.buttonStyle(Lift())
            }
          }
        }
      }.padding(28)
    }
  }
}

struct GamePage: View {
  @EnvironmentObject var m: Model
  @EnvironmentObject var nav: Nav
  let id: String
  var body: some View {
    let g = m.games.first { $0.id == id }
    ScrollView {
      VStack(alignment: .leading, spacing: 18) {
        Button("\u{2039}  All games") { nav.go(.init()) }.buttonStyle(Link())
        if let g {
          ZStack(alignment: .leading) {
            Shot(s: g.matches[0]).blur(radius: 5)
            LinearGradient(colors: [night.opacity(0.9), night.opacity(0.35)], startPoint: .leading, endPoint: .trailing)
            VStack(alignment: .leading, spacing: 22) {
              Text(g.name).font(.system(size: 32, weight: .bold))
              HStack(spacing: 10) {
                Chip(what: "Recordings", value: "\(g.matches.count)")
                Chip(what: "Time played", value: played(g.ms))
                Chip(what: "Longest", value: played(g.matches.map(\.durationMs).max() ?? 0))
                Chip(what: "Marked moments", value: "\(g.matches.map(\.markers.count).reduce(0, +))")
              }
            }.padding(26)
          }.frame(height: 188).clipShape(RoundedRectangle(cornerRadius: 18)).overlay(RoundedRectangle(cornerRadius: 18).strokeBorder(.white.opacity(0.08)))
          Text(g.matches.count == 1 ? "1 recording" : "\(g.matches.count) recordings").font(.system(size: 18, weight: .semibold)).padding(.top, 6)
          LazyVGrid(columns: [GridItem(.adaptive(minimum: 250, maximum: 400), spacing: 18)], spacing: 18) {
            ForEach(g.matches) { s in
              Button { if s.state != "recording" { nav.go(.init(place: .match, game: id, match: s.id)) } } label: {
                VStack(alignment: .leading, spacing: 0) {
                  Shot(s: s).aspectRatio(16 / 9, contentMode: .fit).overlay(alignment: .bottomTrailing) {
                    Text(s.state == "recording" ? "Recording" : length(s.durationMs)).font(.system(size: 12, weight: .medium)).padding(.horizontal, 8).padding(.vertical, 4).background(.black.opacity(0.65), in: RoundedRectangle(cornerRadius: 7)).padding(9)
                  }
                  VStack(alignment: .leading, spacing: 4) {
                    Text(when(s.started)).font(.system(size: 14.5, weight: .semibold))
                    Text(s.markers.isEmpty ? "No marked moments" : s.markers.count == 1 ? "1 marked moment" : "\(s.markers.count) marked moments").font(.system(size: 12.5)).foregroundStyle(muted)
                  }.padding(14)
                }.background(panel.opacity(0.80)).clipShape(RoundedRectangle(cornerRadius: 16)).contentShape(RoundedRectangle(cornerRadius: 16))
              }.buttonStyle(Lift())
            }
          }
        }
      }.padding(28)
    }
  }
}

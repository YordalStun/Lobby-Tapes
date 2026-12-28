import AVKit
import LobbyCore
import LobbyRecorder
import SwiftUI

let night = Color(red: 0.047, green: 0.039, blue: 0.09), panel = Color(red: 0.09, green: 0.08, blue: 0.16)
let cyan = Color(red: 0.13, green: 0.83, blue: 0.93), violet = Color(red: 0.66, green: 0.33, blue: 0.97), gold = Color(red: 0.96, green: 0.62, blue: 0.04)
func length(_ ms: Int) -> String { let s = ms / 1000; return s >= 3600 ? String(format: "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60) : String(format: "%d:%02d", s / 60, s % 60) }

@main
struct LobbyTapesApp: App {
  @StateObject var model = Model.shared
  @NSApplicationDelegateAdaptor(Delegate.self) var delegate
  var body: some Scene {
    Window("Lobby Tapes", id: "main") { MainView().environmentObject(model).frame(minWidth: 860, minHeight: 560).preferredColorScheme(.dark).tint(violet) }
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
  func applicationShouldTerminateAfterLastWindowClosed(_ a: NSApplication) -> Bool { false }  // it goes on in the menu bar
  func applicationShouldTerminate(_ a: NSApplication) -> NSApplication.TerminateReply {
    Task { @MainActor in
      await Model.shared.stop()  // the file is finished first
      if Model.shared.joined { try? await Model.shared.crew.here(state: "offline") }
      a.reply(toApplicationShouldTerminate: true)
    }
    return .terminateLater
  }
}

struct Card<C: View>: View {
  @ViewBuilder var content: C
  var body: some View { content.padding(16).frame(maxWidth: .infinity, alignment: .leading).background(panel, in: RoundedRectangle(cornerRadius: 14)) }
}

struct MainView: View {
  @EnvironmentObject var m: Model
  enum Tab: String, CaseIterable { case library = "Library", crew = "Crew", settings = "Settings" }
  @State var tab = Tab(rawValue: ProcessInfo.processInfo.environment["LT_TAB"] ?? "") ?? .library
  @State var open: Session?

  var body: some View {
    VStack(spacing: 0) {
      HStack(spacing: 14) {
        VStack(alignment: .leading, spacing: 1) {
          Text("Lobby Tapes").font(.title2.bold())
          Text("Mac \(Model.version), goes with build \(Crew.build)").font(.caption).foregroundStyle(.secondary)
        }
        Spacer()
        if let r = m.recording {
          TimelineView(.periodic(from: .now, by: 1)) { _ in Label("\(r.session.gameName)  \(length(r.elapsedMs))", systemImage: "record.circle.fill").foregroundStyle(.red) }
          Button("Mark") { m.mark() }
          Button("Stop") { Task { await m.stop(byHand: true) } }
        } else {
          Text(m.auto ? "Watching for games" : "Auto-recording is off").foregroundStyle(.secondary)
          RecordMenu()
        }
        Picker("", selection: $tab) { ForEach(Tab.allCases, id: \.self) { Text($0.rawValue) } }.pickerStyle(.segmented).labelsHidden().frame(width: 240)
      }.padding(16)
      Divider()
      if !m.allowed { Permission() }
      Group {
        switch tab {
        case .library: if let s = open { MatchView(s: s) { open = nil } } else { LibraryView(open: $open) }
        case .crew: if m.joined { CrewView() } else { JoinView() }
        case .settings: SettingsView()
        }
      }.frame(maxWidth: .infinity, maxHeight: .infinity)
    }
    .background(night)
    .overlay(alignment: .bottom) { if !m.note.isEmpty { Text(m.note).padding(.horizontal, 18).padding(.vertical, 10).background(panel, in: Capsule()).overlay(Capsule().stroke(cyan.opacity(0.5))).padding(20) } }
  }
}

struct Permission: View {
  var body: some View {
    HStack {
      VStack(alignment: .leading, spacing: 3) {
        Text("Lobby Tapes can't record yet").font(.headline)
        Text("Your Mac asks first. Switch Lobby Tapes on under Screen Recording, then open it again.").foregroundStyle(.secondary)
      }
      Spacer()
      Button("Open System Settings") {
        ScreenRecorder.ask()
        NSWorkspace.shared.open(URL(string: "x-apple.systempreferences:com.apple.preference.security?Privacy_ScreenCapture")!)
      }.buttonStyle(.borderedProminent)
    }.padding(16).background(gold.opacity(0.14))
  }
}

struct RecordMenu: View {
  @EnvironmentObject var m: Model
  var body: some View {
    Menu("Record") {
      ForEach(NSWorkspace.shared.runningApplications.filter { $0.activationPolicy == .regular && $0 != .current }, id: \.processIdentifier) { a in
        Button(a.localizedName ?? "?") { Task { await m.record(a) } }
      }
    }.fixedSize().disabled(!m.allowed)
  }
}

struct Thumb: View {
  let s: Session
  @State var image: CGImage?
  var body: some View {
    ZStack {
      Rectangle().fill(LinearGradient(colors: [panel, violet.opacity(0.35)], startPoint: .top, endPoint: .bottom))
      if let image { Image(decorative: image, scale: 1).resizable().scaledToFill() }
    }.aspectRatio(16 / 9, contentMode: .fit).clipShape(RoundedRectangle(cornerRadius: 10))
      .task(id: s.durationMs) { if let v = s.video, s.state != "recording" { image = await Videos.thumbnail(v, atMs: s.durationMs * 2 / 5) } }
  }
}

struct LibraryView: View {
  @EnvironmentObject var m: Model
  @Binding var open: Session?
  var body: some View {
    if m.matches.isEmpty {
      VStack(spacing: 8) {
        Text("Nothing recorded yet").font(.title2.bold())
        Text("Start a game and it's recorded by itself, or pick an app under Record.").foregroundStyle(.secondary)
      }
    } else {
      ScrollView {
        LazyVGrid(columns: [GridItem(.adaptive(minimum: 240), spacing: 18)], spacing: 18) {
          ForEach(m.matches) { s in
            Button { if s.state != "recording" { open = s } } label: {
              VStack(alignment: .leading, spacing: 4) {
                Thumb(s: s)
                Text(s.gameName).font(.headline).lineLimit(1)
                Text(s.state == "recording" ? "Recording now" : "\(s.started?.formatted(date: .abbreviated, time: .shortened) ?? "")  \u{00B7}  \(length(s.durationMs))").font(.callout).foregroundStyle(.secondary)
              }
            }.buttonStyle(.plain)
          }
        }.padding(20)
      }
    }
  }
}

struct MatchView: View {
  @EnvironmentObject var m: Model
  let s: Session
  let back: () -> Void
  @State var player = AVPlayer()
  @State var track = 0
  @State var from = 0.0
  @State var to = 30.0
  @State var sure = false
  var body: some View {
    VStack(alignment: .leading, spacing: 12) {
      HStack {
        Button { back() } label: { Label("Library", systemImage: "chevron.left") }.buttonStyle(.plain).foregroundStyle(cyan)
        Text(s.gameName).font(.title2.bold())
        Spacer()
        if s.trackNames.count > 1 {
          Picker("Sound", selection: $track) { ForEach(Array(s.trackNames.enumerated()), id: \.offset) { Text($0.element).tag($0.offset) } }.frame(width: 200).onChange(of: track) { _ in pick() }
        }
        Button("Show in Finder") { if let v = s.video { NSWorkspace.shared.activateFileViewerSelecting([v]) } }
        Button("Delete", role: .destructive) { sure = true }
      }
      VideoPlayer(player: player).clipShape(RoundedRectangle(cornerRadius: 12))
      HStack(spacing: 10) {
        ForEach(s.markers.prefix(8)) { k in Button("\(length(k.timeMs)) \(k.label)") { player.seek(to: CMTime(value: CMTimeValue(max(0, k.timeMs - 5000)), timescale: 1000)); player.play() } }
        Spacer()
        Button("Clip starts here (\(length(Int(from * 1000))))") { from = now; to = max(to, from + 5) }
        Button("Ends here (\(length(Int(to * 1000))))") { to = max(now, from + 1) }
        Button("Save clip") { Task { await m.clip(s, from: Int(from * 1000), to: Int(to * 1000)) } }.buttonStyle(.borderedProminent)
      }
    }.padding(20)
      .task { if let v = s.video { player.replaceCurrentItem(with: AVPlayerItem(url: v)); to = min(30, Double(s.durationMs) / 1000); try? await Task.sleep(nanoseconds: 300_000_000); pick() } }
      .onDisappear { player.pause(); player.replaceCurrentItem(with: nil) }
      .confirmationDialog("Delete this \(s.gameName) recording?", isPresented: $sure) { Button("Move to the Trash", role: .destructive) { player.replaceCurrentItem(with: nil); m.delete(s); back() } }
  }
  var now: Double { max(0, CMTimeGetSeconds(player.currentTime())) }
  func pick() {  // one track at a time, else they're all heard together
    let sound = player.currentItem?.tracks.filter { $0.assetTrack?.mediaType == .audio } ?? []
    for (i, t) in sound.enumerated() { t.isEnabled = i == track }
  }
}

struct SettingsView: View {
  @EnvironmentObject var m: Model
  var body: some View {
    Form {
      Section("Recording") {
        Toggle("Record games by itself", isOn: $m.auto)
        Toggle("Record my microphone", isOn: $m.mic)
        Picker("Frames a second", selection: $m.fps) { ForEach([30, 60, 120], id: \.self) { Text("\($0)") } }
        Picker("At most", selection: $m.maxHeight) { Text("1080p").tag(1080); Text("1440p").tag(1440); Text("4K").tag(2160) }
        Picker("Quality", selection: $m.mbps) { Text("Automatic").tag(0); ForEach([8, 12, 24, 40, 60], id: \.self) { Text("\($0) Mbit/s").tag($0) } }
        Toggle("H.265: smaller files, not every PC plays them", isOn: $m.hevc)
      }
      Section("Keys") { LabeledContent("Mark a moment", value: "Control + Option + M") }
      Section("Files") { LabeledContent("Recordings", value: "Movies/Lobby Tapes"); Button("Open the folder") { NSWorkspace.shared.open(m.root) } }
    }.formStyle(.grouped).scrollContentBackground(.hidden)
  }
}

import AVFoundation
import LobbyCore
import LobbyRecorder
import ServiceManagement
import simd
import SwiftUI

/// The first setup: from the tape in the moss, through the forest, to the hut where the crew is. The pages stand in the forest,
/// so while you walk they're seen from where you are (setup-walk.json, the same as on Windows).
@MainActor
final class Setup: ObservableObject {
  enum Step: Int { case welcome, allow, voice, quality, folder, start, crew, invite, done }  // the stop of the walk it's at
  @Published private(set) var step = Step.welcome
  @Published private(set) var shown = 0.0           // how much of the page is there
  @Published private(set) var seen = matrix_identity_double3x3  // from the film's 1280 x 768 to where it's seen
  @Published private(set) var walking = false
  @Published private(set) var filmed = false        // the films are here
  @Published private(set) var began = false
  let film = WalkFilm()
  private let films = SetupFilms.shared
  private var walks: [String: SetupFilms.Walk] = [:]
  private var timer: Timer?
  private var next: Step?
  private var leg = "", risen = false, left = 0.0
  private var loops: [String: AVAudioPlayer] = [:], once: [AVAudioPlayer] = []
  var finished: () -> Void = {}

  // ---- sounds
  private var loud: Float { let l = Look.shared, v = Float(l.volume / 70); return l.sounds && l.active ? v * v : 0 }
  func settle() { for p in loops.values where p.volume > 0 { p.setVolume(loud, fadeDuration: 0.2) }; if loud == 0 { once.forEach { $0.stop() } } }
  private func loop(_ n: String, _ v: Float, _ fade: Double) {
    if loops[n] == nil, let f = films.file(n + ".m4a"), let p = try? AVAudioPlayer(contentsOf: f) { p.numberOfLoops = -1; p.volume = 0; loops[n] = p }
    guard let p = loops[n] else { return }
    if !p.isPlaying { p.play() }
    p.setVolume(v * loud, fadeDuration: fade)
  }
  private func play(_ n: String) {
    once.removeAll { !$0.isPlaying }
    guard loud > 0, let f = films.file(n + ".m4a"), let p = try? AVAudioPlayer(contentsOf: f) else { return }
    p.volume = loud
    p.play()
    once.append(p)
  }
  private func surroundings(_ s: Step) {  // the fire is heard more the closer you are to it, the forest softer behind the walls
    if s.rawValue >= 7 { loop("forest", 0, 2.4); loop("forest-in", 1, 2.4); loop("fire", s == .invite ? 0.7 : 1, 2.6) }
    else { loop("forest", 1, 0.8); loops["forest-in"]?.setVolume(0, fadeDuration: 0.8); loops["fire"]?.setVolume(0, fadeDuration: 0.8) }
  }

  // ---- the walk
  private func stop(_ s: Step) -> String { s == .welcome ? "logo" : "stop\(s.rawValue)" }
  private func ahead() {
    guard filmed else { return }
    let s = step.rawValue
    film.ready(stop(step), films.file(stop(step) + ".mp4"), round: true)
    if s < 8 { film.ready("leg\(s + 1)", films.file("leg\(s + 1).mp4"), round: false); film.ready("stop\(s + 1)", films.file("stop\(s + 1).mp4"), round: true) }
    if step == .crew { film.ready("up", films.file("up.mp4"), round: false) }
  }
  func begin(withFilm: Bool) {
    guard !began else { return }
    began = true
    filmed = withFilm && Look.shared.moving
    walks = films.walks()
    // macOS wants the app opened again after allowing it to record: go on where that was.
    step = Step(rawValue: UserDefaults.standard.integer(forKey: "setupStep")).flatMap { $0 == .allow ? .allow : nil } ?? .welcome
    if filmed {
      if step == .welcome { film.ready("intro", films.file("intro.mp4"), round: false) }
      ahead()
      let t = Timer(timeInterval: 1 / 60, repeats: true) { [weak self] _ in MainActor.assumeIsolated { self?.tick() } }
      RunLoop.main.add(t, forMode: .common)
      timer = t
    }
    surroundings(step)
    if filmed && step == .welcome && film.walk("intro", then: "logo", fade: 0, over: {}) {
      play("intro")
      // Its first seconds belong to the tape.
      DispatchQueue.main.asyncAfter(deadline: .now() + 4.4) { self.rise(1) }
    } else {
      film.stand(stop(step), fade: 0.4)
      DispatchQueue.main.asyncAfter(deadline: .now() + 0.4) { self.rise(0.8) }
    }
  }
  private func rise(_ s: Double) { withAnimation(.easeInOut(duration: s)) { shown = 1 } }

  func go(_ to: Step) {
    guard to != step, next == nil else { return }
    UserDefaults.standard.set(to.rawValue, forKey: "setupStep")
    let back = to.rawValue < step.rawValue, one = to.rawValue == step.rawValue + 1, name = "leg\(to.rawValue)"
    surroundings(to)
    withAnimation(.easeIn(duration: 0.32)) { shown = 0 }
    if filmed && one && !back {
      film.ready(name, films.file(name + ".mp4"), round: false)
      film.ready(stop(to), films.file(stop(to) + ".mp4"), round: true)
      next = to
      leg = name
      risen = false
      if film.walk(name, then: stop(to), fade: 0.25, over: { [weak self] in self?.there() }) {
        walking = true
        play(name)
        return
      }
      next = nil
    }
    if filmed { film.ready(stop(to), films.file(stop(to) + ".mp4"), round: true); film.stand(stop(to), fade: back ? 0.45 : 0.6) }
    DispatchQueue.main.asyncAfter(deadline: .now() + 0.34) { self.step = to; self.ahead(); self.rise(0.4) }
  }
  private func there() {
    if let n = next { step = n }
    if !risen { rise(0.4) }
    next = nil
    walking = false
    seen = matrix_identity_double3x3
    ahead()
  }
  /// In a hurry.
  func hurry() { if walking && leg != "up" && film.time > 1 { film.arrive() } }

  private func tick() {
    guard walking, let w = walks[leg] else { return }
    let at = Int(film.time * 30), n = film.length
    if !risen, leg != "up", n > 0, film.time >= n - 1.05 {  // the new page comes up a little before you're there
      risen = true
      if let t = next { step = t }
      rise(0.8)
    }
    let all = risen ? w.coming : w.leaving, i = min(max(risen ? at - w.coming_from : at, 0), all.count - 1)
    guard i >= 0, all[i].count == 9 else { seen = matrix_identity_double3x3; return }
    let m = all[i]
    seen = double3x3(rows: [SIMD3(m[0], m[1], m[2]), SIMD3(m[3], m[4], m[5]), SIMD3(m[6], m[7], m[8])])
  }

  /// No crew now: look up into the light, and the app comes out of it.
  func up() {
    withAnimation(.easeIn(duration: 0.32)) { shown = 0 }
    leg = "up"
    if filmed && film.walk("up", then: nil, fade: 0.25, over: {}) { walking = true; play("up") }
    loops["forest"]?.setVolume(0, fadeDuration: 2.8)
    DispatchQueue.main.asyncAfter(deadline: .now() + (walking ? 1.65 : 0.35)) { self.finish() }
  }
  func finish() {
    UserDefaults.standard.set(0, forKey: "setupStep")
    play("main")
    for p in loops.values { p.setVolume(0, fadeDuration: 1.2) }
    finished()
    DispatchQueue.main.asyncAfter(deadline: .now() + 2) { [self] in timer?.invalidate(); film.stopAll(); loops.values.forEach { $0.stop() } }
  }
}

struct SetupView: View {
  @EnvironmentObject var m: Model
  @ObservedObject var films = SetupFilms.shared
  @ObservedObject var look = Look.shared
  @StateObject var s = Setup()
  @State var error = ""

  static let cyan = Color(hex: "#22d3ee"), violet = Color(hex: "#a855f7"), white = Color(hex: "#f1eff8"), soft = Color(hex: "#cfccdd"), quiet = Color(hex: "#bdb9cc")

  var body: some View {
    GeometryReader { g in
      let W = g.size.width, H = g.size.height, k = min(max(min(W / 1280, H / 768), 0.74), 1.5)
      ZStack {
        Color(hex: "#05070b")
        if s.filmed { WalkHost(film: s.film) }
        else if s.began, let f = look.themes.first(where: { $0.id == "forest" }) { Film(picture: f.picture(.library), film: f.film(.library), moving: look.moving); Color.black.opacity(0.3) }
        if s.began {
          shade.opacity(s.shown)
          page.frame(width: 1280, height: 768).scaleEffect(k).frame(width: W, height: H)
            .projectionEffect(standing(s.seen, W, H)).opacity(s.shown).allowsHitTesting(s.shown > 0.9 && !s.walking)
          marks
        } else { waiting }
      }.frame(width: W, height: H).clipped().contentShape(Rectangle()).onTapGesture { s.hurry() }
    }.ignoresSafeArea().foregroundStyle(Self.white).preferredColorScheme(.dark)
      .onAppear {
        s.finished = { m.welcomed = true; withAnimation(.easeInOut(duration: 1.25)) { m.settingUp = false }; look.ambience.quiet = false; Task { await m.beat() } }
        look.ambience.quiet = true
        Shots.setup = s
        if !Preset.all.contains(where: { $0.on(m) }) && m.matches.isEmpty || Demo.on { recommend() }  // something is always chosen
        if !look.moving { return s.begin(withFilm: false) }
        if films.ready { s.begin(withFilm: true) }
        films.fetch()
      }
      .onChange(of: films.ready) { if $0 { s.begin(withFilm: true) } }
      .onChange(of: look.sounds) { _ in s.settle() }.onChange(of: look.active) { _ in s.settle() }
      .onChange(of: m.joined) { if $0 && s.step == .invite { s.go(.done) } }
  }

  // From the film's 1280 x 768 to this window, which shows its middle.
  func standing(_ q: double3x3, _ W: CGFloat, _ H: CGFloat) -> ProjectionTransform {
    let c = max(W / 1280, H / 768), x = W / 2 - 640 * c, y = H / 2 - 384 * c
    let t = double3x3(rows: [SIMD3(c, 0, x), SIMD3(0, c, y), SIMD3(0, 0, 1)]), a = t * q * t.inverse
    var p = ProjectionTransform()
    p.m11 = a[0][0]; p.m21 = a[1][0]; p.m31 = a[2][0]
    p.m12 = a[0][1]; p.m22 = a[1][1]; p.m32 = a[2][1]
    p.m13 = a[0][2]; p.m23 = a[1][2]; p.m33 = a[2][2]
    return p
  }

  /// While the first films come in.
  var waiting: some View {
    ZStack {
      if let i = NSImage(contentsOf: Look.resource("themes/forest/library.jpg")) { Color.clear.overlay(Image(nsImage: i).resizable().scaledToFill()).clipped(); Color.black.opacity(0.5) }
      VStack(spacing: 18) {
        Image(nsImage: NSImage(contentsOf: Look.resource("name.png")) ?? NSImage()).resizable().scaledToFit().frame(height: 74)
        Text(films.failed ? "The forest couldn't be fetched. You can set up without it." : "Getting the forest ready\u{2026}").foregroundStyle(Self.soft)
        if !films.failed { Capsule().fill(.white.opacity(0.15)).frame(width: 320, height: 6).overlay(alignment: .leading) { Capsule().fill(Self.grad).frame(width: 320 * films.share, height: 6).animation(.linear(duration: 0.3), value: films.share) } }
        HStack(spacing: 12) {
          if films.failed { Big("Try again") { films.fetch() } }
          Plain("Go on without it") { s.begin(withFilm: false) }
        }.padding(.top, 6)
      }
    }
  }
  static let grad = LinearGradient(colors: [cyan, violet], startPoint: .leading, endPoint: .trailing)

  /// How much darker the picture is behind a page, so the words can be read.
  var shade: some View {
    let side = s.step == .invite, dark: Double = side ? 0.5 : 0.62, wide: CGFloat = side ? 0.42 : 0.6
    let at: UnitPoint = side ? UnitPoint(x: 0.8, y: 0.47) : s.step == .crew ? UnitPoint(x: 0.5, y: 0.1) : UnitPoint(x: 0.5, y: 0.52)
    return GeometryReader { g in
      EllipticalGradient(colors: [Color.black.opacity(dark), Color.black.opacity(0)], center: at, startRadiusFraction: 0.05, endRadiusFraction: wide)
        .frame(width: g.size.width, height: g.size.height)
    }.allowsHitTesting(false)
  }

  var marks: some View {
    VStack {
      HStack {
        if s.step != .welcome && s.step != .done { Button { back() } label: { Text("\u{2039}  Back").font(.system(size: 15)).shadow(radius: 6).padding(10).contentShape(Rectangle()) }.buttonStyle(.plain) }
        Spacer()
        Button { look.sounds.toggle() } label: { Image(systemName: look.sounds ? "speaker.wave.2.fill" : "speaker.slash.fill").frame(width: 38, height: 32).background(.black.opacity(0.35), in: Capsule()) }.buttonStyle(.plain)
      }.padding(.horizontal, 22).padding(.top, 34)
      Spacer()
      if (1...6).contains(s.step.rawValue) {
        HStack(spacing: 9) { ForEach(1..<7, id: \.self) { i in Capsule().fill(i == s.step.rawValue ? AnyShapeStyle(Self.grad) : AnyShapeStyle(.white.opacity(0.42))).frame(width: i == s.step.rawValue ? 26 : 7, height: 7) } }
          .padding(.horizontal, 13).padding(.vertical, 8).background(Color(hex: "#0c0e14").opacity(0.62), in: Capsule()).padding(.bottom, 30)
      }
    }.opacity(s.walking || !s.began ? 0 : 1).animation(.easeOut(duration: 0.3), value: s.walking)
  }
  func back() { if let b = Setup.Step(rawValue: s.step.rawValue - 1) { s.go(b) } }

  // ---- the pages, on 1280 x 768

  @ViewBuilder var page: some View {
    switch s.step {
    case .welcome:
      VStack(spacing: 10) {
        Spacer().frame(height: 330)
        Title("Welcome aboard", 62)
        Sub("Just play. We'll catch the big moments.")
        HStack(spacing: 22) {
          Choice(title: "Recommended", text: "We set it all up for you, with quality that suits this Mac.", first: true) { recommend(); s.go(.allow) }
          Choice(title: "Custom", text: "Choose it yourself: your voice, video quality and folder.", first: false) { s.go(.allow) }
        }.padding(.top, 30)
        Text("You can change everything later in Settings.").font(.system(size: 13.5)).foregroundStyle(Self.quiet).padding(.top, 14)
        Spacer()
      }
    case .allow:
      Middle("Can we record your screen?", "Your Mac asks this for every app that does.") {
        Rows([("lock.shield", "Only when a game runs, or when you press Record"), ("internaldrive", "Your recordings stay on this Mac"), ("arrow.clockwise", "Your Mac opens Lobby Tapes again afterwards, and we go on from here")])
        if m.allowed { Label("Lobby Tapes may record", systemImage: "checkmark.circle.fill").foregroundStyle(Color(hex: "#4ade80")).font(.system(size: 16, weight: .semibold)); Big("Next") { s.go(.voice) } }
        else {
          HStack(spacing: 16) {
            Big("Open System Settings") { ScreenRecorder.ask(); NSWorkspace.shared.open(URL(string: "x-apple.systempreferences:com.apple.preference.security?Privacy_ScreenCapture")!) }
            Plain("Later") { s.go(.voice) }
          }
        }
      }
    case .voice:
      Middle("Record your voice too?", "So your laughs and calls are in there.") {
        Rows([("waveform", "On a track of its own, so you can turn it down in a clip"), ("person.2", "Discord and the game get their own as well"), ("slider.horizontal.3", "Change it any time in Settings")])
        HStack(spacing: 16) {
          Big("Yes, record my voice") { Task { m.mic = await AVCaptureDevice.requestAccess(for: .audio); s.go(.quality) } }
          Plain("No, not my voice") { m.mic = false; s.go(.quality) }
        }
      }
    case .quality:
      Middle("Pick your video quality", "Higher looks better, but asks more of your Mac and your drive.") {
        VStack(spacing: 2) { ForEach(Preset.all) { p in Row(p: p, on: p.on(m)) { p.use(m) } } }.padding(10).frame(width: 736).background(Self.box, in: RoundedRectangle(cornerRadius: 20)).overlay(RoundedRectangle(cornerRadius: 20).strokeBorder(.white.opacity(0.13)))
        Big("Next") { s.go(.folder) }
      }
    case .folder:
      Middle("Where should recordings go?", "Every match gets a folder of its own in there.") {
        HStack {
          VStack(alignment: .leading, spacing: 5) {
            Text("Recordings").font(.system(size: 14.5)).foregroundStyle(Self.quiet)
            Text(m.root.path.replacingOccurrences(of: NSHomeDirectory(), with: "~")).font(.system(size: 19, weight: .semibold)).lineLimit(1).truncationMode(.middle)
            Text(free).font(.system(size: 14.5)).foregroundStyle(Self.soft)
          }
          Spacer()
          Plain("Change") { m.pickFolder() }
        }.padding(26).frame(width: 736).background(Self.box, in: RoundedRectangle(cornerRadius: 20)).overlay(RoundedRectangle(cornerRadius: 20).strokeBorder(.white.opacity(0.13)))
        Big("Next") { s.go(.start) }
      }
    case .start:
      Middle("Start with your Mac?", "Then no game is missed, even when you forget about us.") {
        Rows([("menubar.rectangle", "Waits quietly in the menu bar"), ("record.circle", "Only records when a game starts"), ("slider.horizontal.3", "Change it any time in Settings")])
        HStack(spacing: 16) {
          Big("Yes, start with my Mac") { do { try SMAppService.mainApp.register() } catch { self.error = "Your Mac didn't allow that. You can do it later in System Settings, Login Items." }; s.go(.crew) }
          Plain("No, I'll open it myself") { s.go(.crew) }
        }
      }
    case .crew:
      VStack(spacing: 10) {
        Spacer().frame(height: 92)
        Title("Want to join a crew?", 54)
        Sub("Watch the same match from every friend's view.")
        Spacer()
        HStack(spacing: 16) { Big("Yes, join a crew") { s.go(m.joined ? .done : .invite) }; Plain("Not now") { s.up() } }.padding(.bottom, 126)
      }
    case .invite:
      HStack { Spacer(); JoinView(inHut: true) { s.go(.done) }.frame(width: 470).padding(.trailing, 40) }.frame(maxHeight: .infinity)
    case .done:
      VStack(spacing: 14) {
        Spacer().frame(height: 80)
        Title(m.joined ? "You're in" : "You're all set", 62)
        Sub(m.joined ? "\(m.page.crew.isEmpty ? "Your crew" : m.page.crew) can see you now." : "Start a game and we'll take it from here. Join a crew any time from the Crew page.")
        if m.joined && !m.page.members.isEmpty { HStack(spacing: -10) { ForEach(m.page.members.prefix(6)) { Face(name: $0.name, size: 58).overlay(Circle().strokeBorder(.black.opacity(0.6), lineWidth: 2)) } }.padding(.top, 6) }
        Big("Open Lobby Tapes") { s.finish() }.padding(.top, 8)
        Spacer()
      }
    }
  }
  static let box = Color(hex: "#0e0b0c").opacity(0.82)
  var free: String {
    var u = m.root
    while !FileManager.default.fileExists(atPath: u.path) && u.path != "/" { u.deleteLastPathComponent() }
    let n = (try? u.resourceValues(forKeys: [.volumeAvailableCapacityForImportantUsageKey]).volumeAvailableCapacityForImportantUsage) ?? 0
    return "\(ByteCountFormatter.string(fromByteCount: n, countStyle: .file)) free"
  }
  func recommend() { (Preset.all.first { $0.height >= Int((NSScreen.main?.frame.height ?? 1080) * 0.9) } ?? Preset.all[4]).use(m) }

  struct Preset: Identifiable {
    let id: String, what: String, height: Int, fps: Int, mbps: Int
    var perHour: String { String(format: "about %.1f GB an hour", Double(mbps) * 0.45 + 0.35) }  // with its four sound tracks
    // As on Windows (quality_templates in common/src/config.cpp).
    static let all = [Preset(id: "Minion", what: "720p at 30 fps", height: 720, fps: 30, mbps: 4), Preset(id: "Scuttle", what: "1080p at 30 fps", height: 1080, fps: 30, mbps: 6), Preset(id: "Dragon", what: "1080p at 60 fps", height: 1081, fps: 60, mbps: 10),
                      Preset(id: "Baron", what: "1440p at 60 fps", height: 1440, fps: 60, mbps: 16), Preset(id: "Elder Dragon", what: "Your screen's size at 60 fps", height: 2160, fps: 60, mbps: 24)]
    @MainActor func on(_ m: Model) -> Bool { m.fps == fps && m.maxHeight == size && m.mbps == mbps }
    var size: Int { height == 1081 ? 1080 : height }
    @MainActor func use(_ m: Model) { m.fps = fps; m.maxHeight = size; m.mbps = mbps; m.objectWillChange.send() }
  }
  struct Row: View {
    let p: Preset, on: Bool
    let pick: () -> Void
    var body: some View {
      Button { Look.shared.ambience.play("tap"); pick() } label: {
        HStack(spacing: 18) {
          Circle().strokeBorder(on ? SetupView.cyan : .white.opacity(0.4), lineWidth: 2).frame(width: 20, height: 20).overlay { if on { Circle().fill(SetupView.grad).frame(width: 10, height: 10) } }
          VStack(alignment: .leading, spacing: 2) { Text(p.id).font(.system(size: 17, weight: .semibold)); Text(p.what).font(.system(size: 14)).foregroundStyle(SetupView.quiet) }
          Spacer()
          Text(p.perHour).font(.system(size: 14.5)).foregroundStyle(SetupView.soft)
        }.padding(.horizontal, 20).padding(.vertical, 12).background(on ? Color.white.opacity(0.09) : .clear, in: RoundedRectangle(cornerRadius: 12)).contentShape(Rectangle())
      }.buttonStyle(.plain)
    }
  }
}

func Title(_ t: String, _ size: CGFloat) -> some View { Text(t).font(.system(size: size, weight: .bold)).shadow(color: .black.opacity(0.6), radius: 14, y: 3) }
func Sub(_ t: String) -> some View { Text(t).font(.system(size: 19)).foregroundStyle(Color(hex: "#e3e1ee")).shadow(color: .black.opacity(0.8), radius: 8, y: 1) }
struct Middle<C: View>: View {
  let title: String, sub: String
  @ViewBuilder let content: C
  init(_ t: String, _ s: String, @ViewBuilder content: () -> C) { title = t; sub = s; self.content = content() }
  var body: some View { VStack(spacing: 22) { VStack(spacing: 10) { Title(title, 50); Sub(sub) }; content }.frame(maxWidth: .infinity, maxHeight: .infinity) }
}
struct Rows: View {
  let all: [(String, String)]
  init(_ a: [(String, String)]) { all = a }
  var body: some View {
    VStack(spacing: 0) {
      ForEach(Array(all.enumerated()), id: \.offset) { i, r in
        HStack(spacing: 18) { Image(systemName: r.0).font(.system(size: 18)).foregroundStyle(SetupView.grad).frame(width: 26); Text(r.1).font(.system(size: 16.5, weight: .medium)); Spacer() }.padding(.horizontal, 28).padding(.vertical, 17)
        if i < all.count - 1 { Rectangle().fill(.white.opacity(0.08)).frame(height: 1) }
      }
    }.frame(width: 620).background(SetupView.box, in: RoundedRectangle(cornerRadius: 20)).overlay(RoundedRectangle(cornerRadius: 20).strokeBorder(.white.opacity(0.13)))
  }
}
struct Big: View {
  let text: String, go: () -> Void
  init(_ t: String, _ go: @escaping () -> Void) { text = t; self.go = go }
  @State var over = false
  var body: some View {
    Button { Look.shared.ambience.play("tap"); go() } label: {
      Text(text).font(.system(size: 18, weight: .semibold)).foregroundStyle(Color(hex: "#0b0d14")).padding(.horizontal, 32).frame(minWidth: 200, minHeight: 54).background(SetupView.grad, in: RoundedRectangle(cornerRadius: 14)).brightness(over ? 0.08 : 0)
        .shadow(color: SetupView.violet.opacity(over ? 0.55 : 0.3), radius: over ? 20 : 12, y: 6).contentShape(Rectangle())
    }.buttonStyle(.plain).onHover { over = $0 }.keyboardShortcut(.defaultAction).animation(.easeOut(duration: 0.15), value: over)
  }
}
struct Plain: View {
  let text: String, go: () -> Void
  init(_ t: String, _ go: @escaping () -> Void) { text = t; self.go = go }
  @State var over = false
  var body: some View {
    Button { Look.shared.ambience.play("tap"); go() } label: {
      Text(text).font(.system(size: 17, weight: .medium)).padding(.horizontal, 28).frame(minWidth: 130, minHeight: 54).background(Color(hex: "#0e0b0c").opacity(over ? 0.95 : 0.75), in: RoundedRectangle(cornerRadius: 14)).overlay(RoundedRectangle(cornerRadius: 14).strokeBorder(.white.opacity(over ? 0.35 : 0.18))).contentShape(Rectangle())
    }.buttonStyle(.plain).onHover { over = $0 }.animation(.easeOut(duration: 0.15), value: over)
  }
}
struct Choice: View {
  let title: String, text: String, first: Bool, go: () -> Void
  @State var over = false
  var body: some View {
    Button { Look.shared.ambience.play("tap"); go() } label: {
      VStack(alignment: .leading, spacing: 8) {
        HStack { Text(title).font(.system(size: 21, weight: .bold)); Spacer(); Image(systemName: "arrow.right").font(.system(size: 16, weight: .medium)).offset(x: over ? 4 : 0) }
        Text(text).font(.system(size: 15)).foregroundStyle(SetupView.soft).multilineTextAlignment(.leading).fixedSize(horizontal: false, vertical: true)
        Spacer(minLength: 0)
      }.padding(24).frame(width: 370, height: 138).background(SetupView.box, in: RoundedRectangle(cornerRadius: 20))
        .overlay(RoundedRectangle(cornerRadius: 20).strokeBorder(first ? AnyShapeStyle(SetupView.grad) : AnyShapeStyle(.white.opacity(over ? 0.35 : 0.14)), lineWidth: first ? 2 : 1)).offset(y: over ? -3 : 0).contentShape(Rectangle())
    }.buttonStyle(.plain).onHover { over = $0 }.animation(.easeOut(duration: 0.16), value: over)
  }
}

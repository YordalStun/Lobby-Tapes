import AppKit
import AVFoundation
import SwiftUI

extension Color {
  init(hex: String) {
    let n = UInt32(hex.dropFirst(), radix: 16) ?? 0
    self.init(.sRGB, red: Double(n >> 16 & 255) / 255, green: Double(n >> 8 & 255) / 255, blue: Double(n & 255) / 255)
  }
}

/// Where you are in the app. Every theme has a picture, a sound and ways between them (docs/THEMES.md).
enum Place: String, CaseIterable { case library, game, match, crew, settings }

struct Colours: Decodable {  // the app's own, where a theme says nothing
  var night = "#0d0b1c", panel = "#17142a", panel2 = "#231e40", text = "#f1eff8", muted = "#a9a6ba"
  var accent = "#22d3ee", accent2 = "#a855f7", from = "#22d3ee", to = "#a855f7", edge = "#2a2550", well = "#0a0818"
  enum K: String, CodingKey { case night, panel, panel2, text, muted, accent, accent2, from, to, edge, well }
  init() {}
  init(from d: Decoder) throws {
    let c = try d.container(keyedBy: K.self)
    func take(_ k: K, _ v: inout String) { if let x = try? c.decode(String.self, forKey: k) { v = x } }
    take(.night, &night); take(.panel, &panel); take(.panel2, &panel2); take(.text, &text); take(.muted, &muted)
    take(.accent, &accent); take(.accent2, &accent2); take(.from, &from); take(.to, &to); take(.edge, &edge); take(.well, &well)
  }
}

struct Theme: Identifiable {
  var id: String, name: String, line: String
  var colours = Colours()
  var folder: URL?
  static let low = Theme(id: "low", name: "Low performance", line: "Nothing moves, your Mac keeps its power for the game")

  func file(_ name: String) -> URL? {
    guard let f = folder?.appendingPathComponent(name), FileManager.default.fileExists(atPath: f.path) else { return nil }
    return f
  }
  /// A page without its own files shows the Library's.
  func picture(_ p: Place) -> URL? { file(p.rawValue + ".jpg") ?? file("library.jpg") }
  func film(_ p: Place) -> URL? { file(p.rawValue + ".mp4") ?? (file(p.rawValue + ".jpg") == nil ? file("library.mp4") : nil) }
  func sound(_ p: Place) -> URL? { file(p.rawValue + ".m4a") }
}

/// How the pages move on a way: [size, around x, around y, moved x, moved y], spread evenly over the film.
struct Way: Decodable {
  var leaving: [[Double]]?
  var coming: [[Double]]?
  static func pose(_ p: [[Double]]?, _ t: Double) -> [Double] {
    guard let p, !p.isEmpty, p.allSatisfy({ $0.count == 5 }) else { return [1, 0.5, 0.5, 0, 0] }
    let x = min(max(t, 0), 1) * Double(p.count - 1), i = min(Int(x), p.count - 1), j = min(i + 1, p.count - 1), f = x - Double(i)
    return (0..<5).map { p[i][$0] * (1 - f) + p[j][$0] * f }
  }
}

@MainActor
final class Look: ObservableObject {
  static let shared = Look()
  static let resources = ProcessInfo.processInfo.environment["LT_RES"].map { URL(fileURLWithPath: $0) } ?? Bundle.main.resourceURL ?? Bundle.main.bundleURL
  static func resource(_ n: String) -> URL { resources.appendingPathComponent(n) }

  let themes: [Theme]
  @Published private(set) var theme: Theme
  @Published var active = true                 // the window is in use: only then something moves or sounds
  @AppStorage("moving") var moving = true { didSet { objectWillChange.send() } }
  @AppStorage("sounds") var sounds = true { didSet { objectWillChange.send(); ambience.settle() } }
  @AppStorage("volume") var volume = 70.0 { didSet { objectWillChange.send(); ambience.settle() } }
  let ambience = Ambience()

  private init() {
    var all: [Theme] = []
    for id in ["forest", "deep-sea"] {
      struct File: Decodable { var name: String, line: String, colours: Colours? }
      let dir = Look.resource("themes/" + id)
      if let d = try? Data(contentsOf: dir.appendingPathComponent("theme.json")), let f = try? JSONDecoder().decode(File.self, from: d) {
        all.append(Theme(id: id, name: f.name, line: f.line, colours: f.colours ?? Colours(), folder: dir))
      }
    }
    let list = all + [Theme.low]
    themes = list
    let want = ProcessInfo.processInfo.environment["LT_THEME"] ?? UserDefaults.standard.string(forKey: "theme") ?? "forest"
    theme = list.first { $0.id == want } ?? list[0]
  }
  func wear(_ t: Theme) {
    UserDefaults.standard.set(t.id, forKey: "theme")
    withAnimation(.easeInOut(duration: 0.9)) { theme = t }
    ambience.settle()
  }

  func c(_ k: KeyPath<Colours, String>) -> Color { Color(hex: theme.colours[keyPath: k]) }
}

@MainActor var night: Color { Look.shared.c(\.night) }
@MainActor var panel: Color { Look.shared.c(\.panel) }
@MainActor var panel2: Color { Look.shared.c(\.panel2) }
@MainActor var ink: Color { Look.shared.c(\.text) }
@MainActor var muted: Color { Look.shared.c(\.muted) }
@MainActor var accent: Color { Look.shared.c(\.accent) }
@MainActor var accent2: Color { Look.shared.c(\.accent2) }
@MainActor var edge: Color { Look.shared.c(\.edge) }
@MainActor var bright: LinearGradient { LinearGradient(colors: [Look.shared.c(\.from), Look.shared.c(\.to)], startPoint: .leading, endPoint: .trailing) }
let gold = Color(hex: "#f59e0b")

// ---- what's behind the pages

/// A film that goes round, or the still picture when nothing may move.
final class FilmView: NSView {
  private let still = CALayer(), film = AVPlayerLayer()
  private var player: AVQueuePlayer?
  private var loop: AVPlayerLooper?
  private var file: URL?
  override init(frame: NSRect) {
    super.init(frame: frame)
    wantsLayer = true
    layer?.masksToBounds = true
    still.contentsGravity = .resizeAspectFill
    film.videoGravity = .resizeAspectFill
    layer?.addSublayer(still)
    layer?.addSublayer(film)
  }
  required init?(coder: NSCoder) { nil }
  override func layout() {
    super.layout()
    CATransaction.begin()
    CATransaction.setDisableActions(true)
    still.frame = bounds
    film.frame = bounds
    CATransaction.commit()
  }
  override func hitTest(_ p: NSPoint) -> NSView? { nil }
  func show(picture: URL?, film f: URL?, moving: Bool) {
    if still.contents == nil, let picture, let i = NSImage(contentsOf: picture) { still.contents = i.cgImage(forProposedRect: nil, context: nil, hints: nil) }
    if moving, let f, file != f {
      file = f
      let p = AVQueuePlayer()
      p.isMuted = true
      p.preventsDisplaySleepDuringVideoPlayback = false
      loop = AVPlayerLooper(player: p, templateItem: AVPlayerItem(url: f))
      player = p
      film.player = p
    }
    if moving { player?.play() } else { player?.pause() }
  }
  func end() { player?.pause(); loop?.disableLooping(); film.player = nil; player = nil }
}
struct Film: NSViewRepresentable {
  let picture: URL?, film: URL?, moving: Bool
  func makeNSView(context: Context) -> FilmView { FilmView() }
  func updateNSView(_ v: FilmView, context: Context) { v.show(picture: picture, film: film, moving: moving) }
  static func dismantleNSView(_ v: FilmView, coordinator: ()) { v.end() }
}

/// As on Windows: 45% of a very soft copy over it, then night, darker towards the bottom.
struct Backdrop: View {
  @ObservedObject var look = Look.shared
  let place: Place
  let quiet: Bool   // a game or a video is running
  var body: some View {
    ZStack {
      night
      if let p = look.theme.picture(place) {
        Film(picture: p, film: look.theme.film(place), moving: look.moving && look.active && !quiet)
        if let i = Soft.of(p) { GeometryReader { g in Image(nsImage: i).resizable().interpolation(.high).scaledToFill().frame(width: g.size.width, height: g.size.height).clipped() }.opacity(0.45) }
        LinearGradient(stops: [.init(color: night.opacity(0.50), location: 0), .init(color: night.opacity(0.58), location: 0.45), .init(color: night.opacity(0.88), location: 1)], startPoint: .top, endPoint: .bottom)
      }
    }.id(look.theme.id + place.rawValue).transition(.opacity).ignoresSafeArea()
  }
}
enum Soft {  // tiny: stretched out it's as soft as it should be
  @MainActor private static var made: [URL: NSImage] = [:]
  @MainActor static func of(_ u: URL) -> NSImage? {
    if let i = made[u] { return i }
    guard let c = CIImage(contentsOf: u) else { return nil }
    let s = c.clampedToExtent().applyingGaussianBlur(sigma: 34).cropped(to: c.extent).transformed(by: CGAffineTransform(scaleX: 0.1, y: 0.1))
    guard let g = CIContext().createCGImage(s, from: s.extent.integral) else { return nil }
    let i = NSImage(cgImage: g, size: s.extent.size)
    made[u] = i
    return i
  }
}

// ---- how it sounds

@MainActor
final class Ambience {
  private var place: Place?
  private var key = ""
  private var playing: [AVAudioPlayer] = []
  private var once: [String: AVAudioPlayer] = [:]
  private var way: AVAudioPlayer?
  private var next: Timer?
  var quiet = false { didSet { if quiet != oldValue { settle() } } }

  private var loud: Float { let v = Float(Look.shared.volume / 70); return v * v }  // 70 is how loud they were made
  private var may: Bool { Look.shared.sounds && Look.shared.active && !quiet }

  func go(_ p: Place) { place = p; settle() }
  func settle() {
    let f = may ? place.flatMap { Look.shared.theme.sound($0) } : nil
    guard key != (f?.path ?? "") else { playing.last?.setVolume(loud, fadeDuration: 0.2); return }
    key = f?.path ?? ""
    next?.invalidate()
    for p in playing { fade(p, 0.9) }
    playing = []
    if let f { begin(f, 1.2) }
  }
  private func fade(_ p: AVAudioPlayer, _ s: Double) {
    p.setVolume(0, fadeDuration: s)
    DispatchQueue.main.asyncAfter(deadline: .now() + s + 0.1) { p.stop() }
  }
  // Round and round: the last second melts into the first.
  private func begin(_ f: URL, _ s: Double) {
    guard let p = try? AVAudioPlayer(contentsOf: f) else { return }
    p.volume = 0
    p.play()
    p.setVolume(loud, fadeDuration: s)
    playing.append(p)
    next = Timer.scheduledTimer(withTimeInterval: max(2, p.duration - 1.05), repeats: false) { [weak self] _ in
      Task { @MainActor in
        guard let self, self.key == f.path else { return }
        self.playing.removeAll { $0 === p }
        self.fade(p, 1)
        self.begin(f, 1)
      }
    }
  }
  func way(_ f: URL?) {
    guard may, let f, let p = try? AVAudioPlayer(contentsOf: f) else { return }
    p.volume = loud
    p.play()
    way = p
  }
  func play(_ name: String) {
    guard may else { return }
    if once[name] == nil { once[name] = try? AVAudioPlayer(contentsOf: Look.resource("setup-\(name).m4a")) }
    guard let p = once[name] else { return }
    p.volume = loud
    p.currentTime = 0
    p.play()
  }
}

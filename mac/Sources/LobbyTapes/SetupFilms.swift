import AVFoundation
import CryptoKit
import QuartzCore
import SwiftUI

/// The first setup's films and sounds, the same as on Windows. They're big, so they're fetched from the release the first
/// time, one by one in the order they're needed, and each has to have the right fingerprint.
@MainActor
final class SetupFilms: ObservableObject {
  static let shared = SetupFilms()
  struct File: Decodable { let name, tag, sha256: String; let size: Int }
  let folder = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0].appendingPathComponent("LobbyTapes/media")
  @Published private(set) var share = 0.0     // of what the beginning needs, 0...1
  @Published private(set) var ready = false   // enough is here to begin
  @Published private(set) var failed = false
  private let files: [File]
  private var have: Set<String> = []
  private var going = false
  private static let first: Set<String> = ["setup-walk.json", "setup-intro.mp4", "setup-logo.mp4", "setup-intro.m4a", "setup-forest.m4a", "setup-leg1.mp4", "setup-leg1.m4a", "setup-stop1.mp4"]

  private init() {
    files = (try? Data(contentsOf: Look.resource("media.json"))).flatMap { try? JSONDecoder().decode([File].self, from: $0) } ?? []
    for f in files where size(f) == f.size { have.insert(f.name) }  // checked when it came in
    settle()
  }
  private func size(_ f: File) -> Int { (try? FileManager.default.attributesOfItem(atPath: folder.appendingPathComponent(f.name).path)[.size] as? Int) ?? 0 }
  private func settle(_ part: Double = 0) {
    let need = files.filter { SetupFilms.first.contains($0.name) }, all = need.map(\.size).reduce(0, +)
    let here = need.filter { have.contains($0.name) }
    share = all == 0 ? 0 : min(1, (Double(here.map(\.size).reduce(0, +)) + part) / Double(all))
    ready = !need.isEmpty && here.count == need.count
  }
  func file(_ n: String) -> URL? { have.contains("setup-" + n) ? folder.appendingPathComponent("setup-" + n) : nil }

  func fetch() {
    guard !going, have.count < files.count else { return }
    going = true
    failed = false
    // By when it's needed: the beginning, then leg and stop after each other.
    func turn(_ n: String) -> Int {
      if SetupFilms.first.contains(n) { return n.hasSuffix(".json") ? 0 : 1 }
      if n.hasSuffix(".m4a") { return 2 }
      if let d = n.first(where: \.isNumber).flatMap({ $0.wholeNumberValue }) { return 2 + d }
      return 9  // "up" is needed when someone doesn't want a crew
    }
    let todo = files.filter { !have.contains($0.name) }.sorted { (turn($0.name), $0.size) < (turn($1.name), $1.size) }
    Task {
      try? FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
      for f in todo {
        var ok = false
        for go in 0..<3 where !ok {
          if go > 0 { try? await Task.sleep(nanoseconds: 2_000_000_000) }
          ok = await get(f)
        }
        if !ok { failed = true; break }
        have.insert(f.name)
        settle()
      }
      going = false
    }
  }
  private final class Watch: NSObject, URLSessionTaskDelegate {
    let told: (Double) -> Void
    var seen: NSKeyValueObservation?
    init(_ f: @escaping (Double) -> Void) { told = f }
    func urlSession(_ s: URLSession, didCreateTask t: URLSessionTask) { seen = t.progress.observe(\.fractionCompleted) { [told] p, _ in told(p.fractionCompleted) } }
  }
  private func get(_ f: File) async -> Bool {
    let mine = SetupFilms.first.contains(f.name), to = folder.appendingPathComponent(f.name), size = Double(f.size)
    guard let u = URL(string: "https://github.com/YordalStun/Lobby-Tapes/releases/download/\(f.tag)/\(f.name)") else { return false }
    let w = Watch { p in if mine { Task { @MainActor in SetupFilms.shared.settle(p * size) } } }
    guard let (t, a) = try? await URLSession.shared.download(from: u, delegate: w), (a as? HTTPURLResponse)?.statusCode == 200 else { return false }
    let right = await Task.detached { () -> Bool in
      guard let d = try? Data(contentsOf: t, options: .mappedIfSafe) else { return false }
      return SHA256.hash(data: d).map { String(format: "%02x", $0) }.joined() == f.sha256
    }.value
    guard right else { try? FileManager.default.removeItem(at: t); return false }
    try? FileManager.default.removeItem(at: to)
    return (try? FileManager.default.moveItem(at: t, to: to)) != nil
  }

  struct Walk: Decodable {
    var leaving: [[Double]], coming: [[Double]]
    var coming_from: Int
  }
  func walks() -> [String: Walk] {
    struct All: Decodable { var walks: [String: Walk] }
    return file("walk.json").flatMap { try? Data(contentsOf: $0) }.flatMap { try? JSONDecoder().decode(All.self, from: $0) }?.walks ?? [:]
  }
}

/// Plays the walk: a way once, then the place it ends at round and round. The next ones are made ready before they're needed.
final class WalkFilm: NSView {
  private struct Reel { let player: AVQueuePlayer, layer: AVPlayerLayer; var loop: AVPlayerLooper? }
  private var reels: [String: Reel] = [:]
  private var top: String?, then: String?
  private var over: (() -> Void)?
  private var end: NSObjectProtocol?
  override init(frame: NSRect) { super.init(frame: frame); wantsLayer = true; layer?.backgroundColor = NSColor.black.cgColor; layer?.masksToBounds = true }
  required init?(coder: NSCoder) { nil }
  override func hitTest(_ p: NSPoint) -> NSView? { nil }
  override func layout() {
    super.layout()
    CATransaction.begin()
    CATransaction.setDisableActions(true)
    for r in reels.values { r.layer.frame = bounds }
    CATransaction.commit()
  }

  func ready(_ name: String, _ file: URL?, round: Bool) {
    guard reels[name] == nil, let file else { return }
    let p = AVQueuePlayer(), l = AVPlayerLayer(player: p)
    p.isMuted = true
    p.actionAtItemEnd = round ? .advance : .pause
    l.videoGravity = .resizeAspectFill
    l.frame = bounds
    var r = Reel(player: p, layer: l)
    if round { r.loop = AVPlayerLooper(player: p, templateItem: AVPlayerItem(url: file)) } else { p.insert(AVPlayerItem(url: file), after: nil) }
    layer?.insertSublayer(l, at: 0)
    reels[name] = r
  }
  private func bring(_ name: String, fade: Double) {
    guard let r = reels[name], name != top else { return }
    CATransaction.begin()
    CATransaction.setDisableActions(true)
    r.layer.removeFromSuperlayer()
    layer?.addSublayer(r.layer)
    r.layer.opacity = 1
    CATransaction.commit()
    if fade > 0 {
      let a = CABasicAnimation(keyPath: "opacity")
      a.fromValue = 0
      a.toValue = 1
      a.duration = fade
      r.layer.add(a, forKey: "in")
    }
    r.player.play()
    let was = top
    top = name
    if let was { DispatchQueue.main.asyncAfter(deadline: .now() + fade + 0.3) { [weak self] in self?.drop(was) } }
  }
  private func drop(_ name: String) {
    guard name != top, name != then, let r = reels.removeValue(forKey: name) else { return }
    r.player.pause()
    r.loop?.disableLooping()
    r.layer.removeFromSuperlayer()
  }
  func stand(_ name: String, fade: Double) {
    if let end { NotificationCenter.default.removeObserver(end) }
    end = nil
    then = nil
    over = nil
    bring(name, fade: fade)
  }
  /// False if the way isn't here yet.
  func walk(_ name: String, then next: String?, fade: Double, over done: @escaping () -> Void) -> Bool {
    guard let r = reels[name], let i = r.player.currentItem else { return false }
    if let end { NotificationCenter.default.removeObserver(end) }
    then = next
    over = done
    r.player.seek(to: .zero)
    bring(name, fade: fade)
    end = NotificationCenter.default.addObserver(forName: .AVPlayerItemDidPlayToEndTime, object: i, queue: .main) { [weak self] _ in self?.arrive() }
    return true
  }
  func arrive() {
    if let end { NotificationCenter.default.removeObserver(end) }
    end = nil
    let next = then, done = over
    over = nil
    if let next { bring(next, fade: 0.12) }
    then = nil
    done?()
  }
  var time: Double { top.flatMap { reels[$0] }.map { max(0, CMTimeGetSeconds($0.player.currentTime())) } ?? 0 }
  var length: Double { let d = top.flatMap { reels[$0]?.player.currentItem }.map { CMTimeGetSeconds($0.duration) } ?? 0; return d.isFinite ? d : 0 }
  func stopAll() { for n in reels.keys { reels[n]?.player.pause(); reels[n]?.loop?.disableLooping(); reels[n]?.layer.removeFromSuperlayer() }; reels = [:]; top = nil }
}
struct WalkHost: NSViewRepresentable {
  let film: WalkFilm
  func makeNSView(context: Context) -> WalkFilm { film }
  func updateNSView(_ v: WalkFilm, context: Context) {}
}

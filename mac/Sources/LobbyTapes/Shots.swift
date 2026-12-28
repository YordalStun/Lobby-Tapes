import AppKit
import LobbyCore
import LobbyRecorder

/// Pictures of every page, for whoever works on the app (LT_DEMO=1 LT_SHOTS=<folder>).
@MainActor
enum Shots {
  static func take(_ f: URL) async {
    let p = Process()
    p.executableURL = URL(fileURLWithPath: "/usr/sbin/screencapture")
    p.arguments = ["-x", f.path]
    try? p.run()
    while p.isRunning { await wait(0.05) }
  }
  static func wait(_ s: Double) async { try? await Task.sleep(nanoseconds: UInt64(s * 1e9)) }
  static func run(_ m: Model, _ dir: URL) async {
    try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
    NSApp.activate(ignoringOtherApps: true)
    await wait(1.4)
    await take(dir.appendingPathComponent("0-opening.png"))
    await wait(3)
    let spots: [(String, Nav.Spot)] = [("1-home", .init()), ("2-game", .init(place: .game, game: "lol")), ("3-match", .init(place: .match, game: "lol", match: "lol-0")),
                                       ("5-crew", .init(place: .crew)), ("6-settings", .init(place: .settings))]
    for (n, s) in spots {
      m.nav.go(s)
      await wait(4)
      await take(dir.appendingPathComponent(n + ".png"))
      if s.place == .match { m.nav.clipping = true; await wait(1); await take(dir.appendingPathComponent("4-clip.png")); m.nav.clipping = false }
    }
    m.nav.go(.init())
    await wait(3)
    for (n, at) in [("7-way-a", 0.12), ("7-way-b", 0.4), ("7-way-c", 0.85)] {
      m.nav.way.stopAt = at
      m.nav.go(.init(place: .game, game: "lol"))
      await wait(2.5)
      await take(dir.appendingPathComponent(n + ".png"))
      m.nav.way.stopAt = nil
      m.nav.way.cut()
      await wait(0.5)
      m.nav.go(.init())
      await wait(2.5)
    }
    if let sea = Look.shared.themes.first(where: { $0.id == "deep-sea" }) {
      Look.shared.wear(sea)
      await wait(3)
      await take(dir.appendingPathComponent("8-deep-sea.png"))
    }
    NSApp.terminate(nil)
  }
}

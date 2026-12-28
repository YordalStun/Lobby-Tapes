import AppKit
import AVFoundation
import Carbon.HIToolbox
import LobbyCore
import LobbyRecorder
import SwiftUI

@MainActor
final class Model: ObservableObject {
  static let shared = Model()
  static let version = Bundle.main.infoDictionary?["CFBundleShortVersionString"] as? String ?? "dev"

  @AppStorage("auto") var auto = true
  @AppStorage("fps") var fps = 60
  @AppStorage("mbps") var mbps = 0          // 0 = automatic
  @AppStorage("maxHeight") var maxHeight = 1440
  @AppStorage("hevc") var hevc = false
  @AppStorage("mic") var mic = true
  @AppStorage("share") var share = true

  @Published var matches: [Session] = []
  @Published var recording: ScreenRecorder?
  @Published var allowed = ScreenRecorder.allowed()
  @Published var note = ""
  @Published var page = Crew.Page()
  @Published var crewError = ""
  @Published var joined = false
  @Published var progress: [String: Double] = [:]
  @Published var watching = false  // a video is playing: nothing else moves or sounds
  let nav = Nav()

  struct Game: Identifiable { let id, name: String; let matches: [Session]; var ms: Int { matches.map(\.durationMs).reduce(0, +) } }
  var games: [Game] {  // the one played last first
    var order: [String] = [], by: [String: [Session]] = [:]
    for s in matches { if by[s.gameId] == nil { order.append(s.gameId) }; by[s.gameId, default: []].append(s) }
    return order.map { Game(id: $0, name: by[$0]![0].gameName, matches: by[$0]!) }
  }

  @AppStorage("folder") var folder = ""     // where recordings go, "" = Movies/Lobby Tapes
  @AppStorage("welcomed") var welcomed = false
  @Published var settingUp = false
  var root: URL { folder.isEmpty ? FileManager.default.urls(for: .moviesDirectory, in: .userDomainMask)[0].appendingPathComponent("Lobby Tapes") : URL(fileURLWithPath: folder) }
  let cache = FileManager.default.urls(for: .cachesDirectory, in: .userDomainMask)[0].appendingPathComponent("com.lobbytapes.mac/crew")
  let crew: Crew
  private var game: NSRunningApplication?
  private var starting = false, sending = false
  private var why = ""  // why the last recording didn't start
  private var leftAlone: pid_t = 0  // you stopped this one yourself: it isn't started again
  private var hotKey: EventHotKeyRef?

  private init() {
    Crew.build = Int(Bundle.main.infoDictionary?["CFBundleVersion"] as? String ?? "") ?? 0
    crew = Crew(secrets: KeychainSecrets(), machine: Model.machine())
    joined = crew.joined
  }

  static func machine() -> String {
    let e = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("IOPlatformExpertDevice"))
    defer { IOObjectRelease(e) }
    return IORegistryEntryCreateCFProperty(e, "IOPlatformUUID" as CFString, kCFAllocatorDefault, 0)?.takeRetainedValue() as? String ?? "unknown"
  }

  func start() {
    if Demo.on {
      matches = Demo.matches(root)
      page = Demo.page()
      joined = true
      if let d = ProcessInfo.processInfo.environment["LT_SHOTS"] { Task { await Shots.run(self, URL(fileURLWithPath: d)) } }
      return
    }
    try? FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
    refresh()
    settingUp = !welcomed && ProcessInfo.processInfo.environment["LT_TRY"] == nil
    if ProcessInfo.processInfo.environment["LT_TRY"] != nil { Task { await tryOut() } }
    markKey()
    Task { await Videos.recover(root); refresh() }
    Task { while true { await look(); try? await Task.sleep(nanoseconds: 2_000_000_000) } }
    Task { while true { await beat(); try? await Task.sleep(nanoseconds: 30_000_000_000) } }
  }
  /// Another folder for new recordings. What's in the old one stays there.
  func pickFolder() {
    let p = NSOpenPanel()
    p.canChooseDirectories = true
    p.canChooseFiles = false
    p.canCreateDirectories = true
    p.prompt = "Record here"
    guard p.runModal() == .OK, let u = p.url else { return }
    guard FileManager.default.isWritableFile(atPath: u.path) else { return say("We can't write in \(u.lastPathComponent). Choose another folder.") }
    folder = u.lastPathComponent == "Lobby Tapes" ? u.path : u.appendingPathComponent("Lobby Tapes").path
    try? FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
    objectWillChange.send()
    refresh()
  }
  func refresh() { matches = Session.all(in: root) }
  func say(_ t: String) {
    note = t
    Task { try? await Task.sleep(nanoseconds: 6_000_000_000); if note == t { note = "" } }
  }

  // ---- recording

  private func look() async {
    if let g = game, g.isTerminated { await stop() }
    let was = allowed
    allowed = ScreenRecorder.allowed()
    if was != allowed { refresh() }
    guard auto, allowed, !settingUp, recording == nil, !starting, let app = NSWorkspace.shared.frontmostApplication, app.processIdentifier != leftAlone, let url = app.bundleURL else { return }
    let category = Bundle(url: url)?.infoDictionary?["LSApplicationCategoryType"] as? String
    if Games.isGame(path: url.path, category: category, bundleId: app.bundleIdentifier ?? "") { await record(app, quietly: true) }
  }

  func record(_ app: NSRunningApplication, quietly: Bool = false) async {
    guard recording == nil, !starting else { return }
    starting = true
    defer { starting = false }
    if mic && AVCaptureDevice.authorizationStatus(for: .audio) == .notDetermined { _ = await AVCaptureDevice.requestAccess(for: .audio) }
    let g = Games.known(name: app.localizedName ?? "Game", path: app.bundleURL?.path ?? "")
    var o = ScreenRecorder.Options()
    o.fps = fps
    o.kbps = mbps * 1000
    o.maxHeight = maxHeight
    o.hevc = hevc
    o.mic = mic && AVCaptureDevice.authorizationStatus(for: .audio) == .authorized
    do {
      let r = try await ScreenRecorder.start(pid: app.processIdentifier, gameId: g.id, gameName: g.name, root: root, build: "\(Model.version) mac", options: o)
      r.onStopped = { [weak self] _ in Task { @MainActor in await self?.stop() } }
      recording = r
      game = app
      refresh()
      await beat()
    } catch { why = error.localizedDescription; if !quietly { say(why) } }  // a game that's still opening has no window yet: looked at again in a moment
  }

  func stop(byHand: Bool = false) async {
    guard let r = recording else { return }
    if byHand, let g = game { leftAlone = g.processIdentifier }
    recording = nil
    game = nil
    do { try await r.stop(); say("Saved \(r.session.gameName)") } catch { say("The recording of \(r.session.gameName) went wrong: \(error.localizedDescription)") }
    refresh()
    await beat()
  }
  /// Records Chess for some seconds the way you'd play it, and says how that went (for the build).
  private func tryOut() async {
    var said = "", good = false
    mic = false  // nobody is there to allow it
    do {
      let c = NSWorkspace.OpenConfiguration()
      c.activates = true
      let chess = try await NSWorkspace.shared.openApplication(at: URL(fileURLWithPath: "/System/Applications/Chess.app"), configuration: c)
      var fronts: [String] = []
      for i in 0..<40 where recording == nil {
        try await Task.sleep(nanoseconds: 1_000_000_000)
        let f = NSWorkspace.shared.frontmostApplication?.localizedName ?? "nothing"
        if fronts.last != f { fronts.append(f) }
        if i % 10 == 9 && recording == nil && !chess.isActive { chess.activate(options: []); fronts.append("(clicked)") }  // something else came in front: a person would click on the game
      }
      print("in front: \(fronts.joined(separator: ", ")), starting: \(starting), why: \(why)")
      guard let r = recording else { throw Say("it didn't start by itself, allowed: \(ScreenRecorder.allowed()), in front: \(fronts.joined(separator: ", ")), busy starting: \(starting), \(why)") }
      try await Task.sleep(nanoseconds: 4_000_000_000)
      mark()
      try await Task.sleep(nanoseconds: 4_000_000_000)
      let s = try await r.stop()
      let a = AVURLAsset(url: s.video!), len = CMTimeGetSeconds(try await a.load(.duration)), v = try await a.loadTracks(withMediaType: .video), n = try await a.loadTracks(withMediaType: .audio).count
      let size = try await v[0].load(.naturalSize)
      let shot = await Videos.thumbnail(s.video!, atMs: 3000)
      if let shot, let png = NSBitmapImageRep(cgImage: shot).representation(using: .png, properties: [:]) { try? png.write(to: URL(fileURLWithPath: NSHomeDirectory() + "/lobbytapes-try.png")) }
      good = len > 5 && n == 4 && shot != nil && s.markers.count == 1 && s.state == "complete"
      said = "\(s.gameName) \(size) \(len) s, \(n) sound tracks, \(s.markers.count) mark, \(s.state)"
    } catch { said = error.localizedDescription }
    try? "\(good ? "OK" : "NOT OK") \(said)\n".write(toFile: NSHomeDirectory() + "/lobbytapes-try.txt", atomically: true, encoding: .utf8)
    recording = nil
    exit(good ? 0 : 1)
  }
  func mark() { recording?.mark(); if recording != nil { say("Marked") } }

  // Control + Option + M, also in a game.
  private func markKey() {
    var spec = EventTypeSpec(eventClass: OSType(kEventClassKeyboard), eventKind: UInt32(kEventHotKeyPressed))
    InstallEventHandler(GetApplicationEventTarget(), { _, _, _ in
      Task { @MainActor in Model.shared.mark() }
      return noErr
    }, 1, &spec, nil, nil)
    RegisterEventHotKey(UInt32(kVK_ANSI_M), UInt32(controlKey | optionKey), EventHotKeyID(signature: 0x4C54_4150, id: 1), GetApplicationEventTarget(), 0, &hotKey)
  }

  func delete(_ s: Session) {
    do { try FileManager.default.trashItem(at: s.folder, resultingItemURL: nil) } catch { say("Couldn't delete it: \(error.localizedDescription)") }
    refresh()
  }
  func clip(_ s: Session, from: Int, to: Int, volumes: [Int: Float]) async {
    guard let v = s.video else { return }
    let name = "clip-\(from / 1000)-\(to / 1000).mp4", file = s.folder.appendingPathComponent("clips").appendingPathComponent(name)
    do {
      say("Saving the clip\u{2026}")
      try await Videos.mixedClip(v, fromMs: from, toMs: to, volumes: volumes, to: file)
      Session.edit(s.folder) {
        var c = $0.extra["clips"] as? [Json] ?? []
        c.append(["file": file.path, "start_ms": from, "end_ms": to, "label": "Clip"])
        $0.extra["clips"] = c
      }
      say("Clip saved")
      NSWorkspace.shared.activateFileViewerSelecting([file])
    } catch { say("Couldn't save the clip: \(error.localizedDescription)") }
  }

  // ---- the crew

  func beat() async {
    joined = crew.joined
    guard joined else { return }
    do {
      if let r = recording { try await crew.here(state: "in_game", gameId: r.session.gameId, gameName: r.session.gameName) } else { try await crew.here(state: "idle") }
      page = try await crew.page()
      crewError = ""
    } catch { crewError = error.localizedDescription }
    if share && recording == nil && !sending { Task { await sendCopies() } }
  }
  func cached(_ v: Crew.Video) -> URL { cache.appendingPathComponent(v.id + ".mp4") }
  func has(_ v: Crew.Video) -> Bool { FileManager.default.fileExists(atPath: cached(v).path) }
  func get(_ v: Crew.Video) async {
    guard progress[v.id] == nil else { return }
    progress[v.id] = 0
    do { try await crew.download(v, to: cached(v)) { p in Task { @MainActor in if self.progress[v.id] != nil { self.progress[v.id] = p } } } } catch { say(error.localizedDescription) }
    progress[v.id] = nil
  }
  func answer(_ a: Crew.Arrival, yes: Bool) async {
    do { try await crew.answer(a, yes: yes); say(yes ? "Done. That computer is in within a few seconds." : "Kept out.") } catch { say(error.localizedDescription) }
    await beat()
  }
  func leave() { try? crew.leave(); joined = false; page = Crew.Page() }

  /// After a game: a small copy for the crew, as on Windows. Remembered in the same place, so it's never sent twice.
  private func sendCopies() async {
    sending = true
    defer { sending = false }
    for s in matches where s.state != "recording" && s.durationMs > 0 {
      if recording != nil || !share { return }
      let mc = s.extra["multicam"] as? Json ?? [:], st = mc["status"] as? String ?? ""
      guard st != "uploaded", st != "skipped", let began = s.started, Date().timeIntervalSince(began) < 7 * 86400, let v = s.video else { continue }
      let copy = s.folder.appendingPathComponent("multicam.mp4"), key = "up:" + s.id
      var result: Json = ["status": "uploaded"]
      do {
        progress[key] = 0
        if !FileManager.default.fileExists(atPath: copy.path) {
          let half = s.folder.appendingPathComponent("multicam.part.mp4")
          try await Videos.crewCopy(v, to: half)
          try FileManager.default.moveItem(at: half, to: copy)
        }
        _ = try await crew.upload(copy, about: ["kind": "multicam", "session_id": s.id, "game_id": s.gameId, "game_name": s.gameName, "match_key": "",
                                                "start_utc": s.raw["started_utc"] as? String ?? "", "duration_ms": s.durationMs, "tracks": ["Full mix"]],
                                  stop: { false }, progress: { p in Task { @MainActor in if self.progress[key] != nil { self.progress[key] = p } } })
        try? FileManager.default.removeItem(at: copy)
      } catch let e as Say where e.why == "too_big" { result = ["status": "skipped", "reason": e.text]; try? FileManager.default.removeItem(at: copy) }
      catch { progress[key] = nil; return }  // out of reach: next time
      progress[key] = nil
      Session.edit(s.folder) { $0.extra["multicam"] = result }
    }
    refresh()
  }
}

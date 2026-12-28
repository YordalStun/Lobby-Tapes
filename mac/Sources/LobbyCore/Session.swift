import Foundation

public typealias Json = [String: Any]

public enum Clock {
  static let iso: ISO8601DateFormatter = { let f = ISO8601DateFormatter(); f.formatOptions = [.withInternetDateTime]; return f }()
  public static func utc(_ d: Date) -> String { iso.string(from: d) }
  public static func date(_ s: String) -> Date? { iso.date(from: s) }
}

/// One recorded match: the session.json in its folder, the same file Windows writes.
/// It's kept as it was read, so what a newer version or Windows put in stays in.
public struct Session: Identifiable {
  public var raw: Json
  public var folder: URL

  public struct File { public var name: String; public var startMs: Int; public var durationMs: Int }
  public struct Marker: Identifiable { public var id: String; public var timeMs: Int; public var label: String }

  public var id: String { raw["id"] as? String ?? "" }
  public var gameId: String { raw["game_id"] as? String ?? "" }
  public var gameName: String { let n = raw["game_name"] as? String ?? ""; return n.isEmpty ? gameId : n }
  public var state: String { get { raw["state"] as? String ?? "recording" } set { raw["state"] = newValue } }
  public var started: Date? { Clock.date(raw["started_utc"] as? String ?? "") }
  public var kept: Bool { get { raw["kept"] as? Bool ?? false } set { raw["kept"] = newValue } }
  public var extra: Json { get { raw["extra"] as? Json ?? [:] } set { raw["extra"] = newValue } }
  public var files: [File] {
    (raw["files"] as? [Json] ?? []).map { File(name: $0["name"] as? String ?? "", startMs: $0["start_ms"] as? Int ?? 0, durationMs: $0["duration_ms"] as? Int ?? 0) }
  }
  public var trackNames: [String] { (raw["tracks"] as? [Json] ?? []).map { $0["name"] as? String ?? "" } }
  public var durationMs: Int { files.map { $0.startMs + $0.durationMs }.max() ?? 0 }
  public var video: URL? { files.first.map { folder.appendingPathComponent($0.name) } }
  public var markers: [Marker] {
    (raw["markers"] as? [Json] ?? []).map { Marker(id: $0["id"] as? String ?? "", timeMs: $0["time_ms"] as? Int ?? 0, label: $0["label"] as? String ?? "") }
  }

  /// Tracks as Windows names them, in the order they're in the file.
  public static let tracks: [(name: String, source: String)] = [("Full mix", "mix"), ("Mic", "mic"), ("Discord", "discord"), ("Game", "game")]

  public static func new(gameId: String, gameName: String, in root: URL, at now: Date, build: String, encoder: String, width: Int, height: Int) -> Session {
    let f = DateFormatter()
    f.locale = Locale(identifier: "en_US_POSIX")
    f.dateFormat = "yyyy-MM-dd_HHmm"
    var id = f.string(from: now) + "_" + gameId, n = 2
    while FileManager.default.fileExists(atPath: root.appendingPathComponent(id).path) { id = f.string(from: now) + "_" + gameId + "_\(n)"; n += 1 }
    let tracks: [Json] = Session.tracks.enumerated().map { ["index": $0.offset, "name": $0.element.name, "source": $0.element.source] }
    let raw: Json = [
      "schema": 1, "id": id, "game_id": gameId, "game_name": gameName, "started_utc": Clock.utc(now), "ended_utc": "", "state": "recording",
      "app_build": build, "encoder": encoder, "kept": false, "markers": [Json](), "highlights": [Json](), "tracks": tracks,
      "files": [["name": "recording.mp4", "start_ms": 0, "duration_ms": 0, "width": width, "height": height] as Json],
      "extra": ["mix_has_mic": true, "mix_no_rest": true] as Json,
    ]
    return Session(raw: raw, folder: root.appendingPathComponent(id))
  }

  public mutating func mark(_ label: String, atMs ms: Int) {
    var all = raw["markers"] as? [Json] ?? []
    let last = all.compactMap { ($0["id"] as? String).flatMap { $0.hasPrefix("m_") ? Int($0.dropFirst(2)) : nil } }.max() ?? 0
    all.append(["id": String(format: "m_%04d", last + 1), "time_ms": ms, "source": "manual", "label": label, "weight": "normal", "detail": Json()])
    raw["markers"] = all.sorted { ($0["time_ms"] as? Int ?? 0) < ($1["time_ms"] as? Int ?? 0) }
  }

  public mutating func finish(durationMs: Int, at now: Date, state: String = "complete") {
    var f = raw["files"] as? [Json] ?? []
    if !f.isEmpty { f[0]["duration_ms"] = durationMs }
    raw["files"] = f
    raw["ended_utc"] = Clock.utc(now)
    self.state = state
  }

  public func save() throws {
    try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
    try JSONSerialization.data(withJSONObject: raw, options: [.prettyPrinted, .sortedKeys]).write(to: folder.appendingPathComponent("session.json"), options: .atomic)
  }

  public static func load(_ folder: URL) -> Session? {
    guard let d = try? Data(contentsOf: folder.appendingPathComponent("session.json")), let j = try? JSONSerialization.jsonObject(with: d) as? Json else { return nil }
    return Session(raw: j, folder: folder)
  }

  /// Changes the file as it is now: someone else may have added to it since it was read.
  @discardableResult
  public static func edit(_ folder: URL, _ change: (inout Session) -> Void) -> Session? {
    lock.lock()
    defer { lock.unlock() }
    guard var s = load(folder) else { return nil }
    change(&s)
    return (try? s.save()) == nil ? nil : s
  }
  private static let lock = NSLock()

  /// Every match in the folder, newest first.
  public static func all(in root: URL) -> [Session] {
    let dirs = (try? FileManager.default.contentsOfDirectory(at: root, includingPropertiesForKeys: nil, options: .skipsHiddenFiles)) ?? []
    return dirs.filter { !FileManager.default.fileExists(atPath: $0.appendingPathComponent(".deleted").path) }.compactMap(load).sorted { $0.id > $1.id }
  }
}

public enum Games {
  /// Same as gl::games::slug, so a game has one id on both systems.
  public static func slug(_ name: String) -> String {
    let s = String(name.lowercased().filter { $0.isASCII && ($0.isLetter || $0.isNumber) }.prefix(32))
    return s.isEmpty ? "game" : s
  }

  /// Is this app a game? It says so itself, or it lies where Steam puts games.
  public static func isGame(path: String, category: String?, bundleId: String) -> Bool {
    let never = ["com.valvesoftware.steam", "com.epicgames.launcher", "net.battle.app", "com.riotgames.riotclient", "com.hnc.discord", "com.lobbytapes.mac"]
    if never.contains(bundleId.lowercased()) { return false }
    if let c = category?.lowercased(), c.hasSuffix("games") || c.hasSuffix("-games") { return true }
    let p = path.lowercased()
    return p.contains("/steamapps/common/") || p.contains("/league of legends.app/contents/lol/game/") || bundleId.lowercased().contains("leagueoflegends")
  }

  public static func known(name: String, path: String) -> (id: String, name: String) {
    if path.lowercased().contains("league of legends") || name.lowercased().contains("league of legends") { return ("lol", "League of Legends") }
    return (slug(name), name)
  }
}

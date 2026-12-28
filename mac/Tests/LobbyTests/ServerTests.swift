import XCTest
@testable import LobbyCore

/// A whole crew against the real server (LT_SERVER = the gl_server program), as the Windows app's --server-test does.
final class ServerTests: XCTestCase {
  func testCrew() async throws {
    guard let exe = ProcessInfo.processInfo.environment["LT_SERVER"] else { throw XCTSkip("LT_SERVER isn't set") }
    Crew.build = 269
    let dir = FileManager.default.temporaryDirectory.appendingPathComponent("srv-" + UUID().uuidString)
    let p = Process()
    p.executableURL = URL(fileURLWithPath: exe)
    p.arguments = ["--data", dir.path, "--port", "18443"]
    try p.run()
    defer { p.terminate(); p.waitUntilExit(); try? FileManager.default.removeItem(at: dir) }
    try await Task.sleep(nanoseconds: 3_000_000_000)
    func ask(_ a: String...) throws -> String {
      let q = Process(), o = Pipe()
      q.executableURL = p.executableURL
      q.arguments = ["--data", dir.path, "--port", "18443"] + a
      q.standardOutput = o
      try q.run()
      let d = o.fileHandleForReading.readDataToEndOfFile()
      q.waitUntilExit()
      return String(decoding: d, as: UTF8.self)
    }
    var setup = try Invite(pasted: try ask("--setup-code"))
    setup.host = "127.0.0.1"
    setup.port = 18443

    var wrong = setup
    wrong.tag = (wrong.tag.first == "A" ? "B" : "A") + wrong.tag.dropFirst()
    do { _ = try await Crew.Door(wrong).look(); XCTFail("a server that isn't the one in the line has to be refused") } catch { XCTAssertTrue(error.localizedDescription.contains("isn't the one"), "\(error)") }

    let sam = Crew(secrets: MemorySecrets(), machine: "mac-1"), door = Crew.Door(setup)
    let first = try await door.look()
    XCTAssertEqual(first.kind, "setup")
    try await door.join(username: "sam", name: "Sam", password: "a-good-password", crewName: "Test crew", into: sam)
    var page = try await sam.page()
    XCTAssertEqual(page.crew, "Test crew")

    var line = try Invite(pasted: page.invite)
    line.host = "127.0.0.1"
    line.port = 18443
    let ana = Crew(secrets: MemorySecrets(), machine: "mac-2")
    try await Crew.Door(line).join(username: "ana", name: "Ana", password: "anas-password", into: ana)

    // The same person on another computer: the first one says yes.
    let laptop = Crew(secrets: MemorySecrets(), machine: "mac-3"), again = Crew.Door(line)
    do { _ = try await again.again(username: "ana", password: "not-it", computer: "x"); XCTFail("wrong password") } catch { XCTAssertEqual((error as? Say)?.why, "wrong_password") }
    let t = try await again.again(username: "ana", password: "anas-password", computer: "MacBook")
    let early = try await again.answered(t, password: "anas-password", into: laptop)
    XCTAssertFalse(early)
    page = try await ana.page()
    XCTAssertEqual(page.arrivals.map(\.check), [t.check])
    try await ana.answer(page.arrivals[0], yes: true)
    let inside = try await again.answered(t, password: "anas-password", into: laptop)
    XCTAssertTrue(inside)
    page = try await laptop.page()
    XCTAssertEqual(page.members.count, 2)

    // A video there and back, in more than one part.
    try await ana.here(state: "in_game", gameId: "lol", gameName: "League of Legends")
    let file = dir.appendingPathComponent("v.bin"), data = Data((0..<20_000_000).map { UInt8(truncatingIfNeeded: $0 &* 131 &+ 7) })
    try data.write(to: file)
    let id = try await ana.upload(file, about: ["kind": "multicam", "session_id": "s1", "game_id": "lol", "game_name": "League of Legends", "duration_ms": 1000, "tracks": ["Full mix"]])
    page = try await sam.page()
    XCTAssertEqual(page.members.first { $0.id == "ana" }?.state, "in_game")
    let v = try XCTUnwrap(page.videos.first { $0.id == id })
    let got = dir.appendingPathComponent("got/v.mp4")
    try await sam.download(v, to: got) { _ in }
    XCTAssertEqual(try Data(contentsOf: got), data)
    let users = try ask("--list-users")
    XCTAssertTrue(users.contains("ana"))
  }
}

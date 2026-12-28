import XCTest
@testable import LobbyCore
@testable import LobbyRecorder

/// The same cases as tests/test_invite.cpp: both apps have to read a line the same way.
final class CoreTests: XCTestCase {
  let tag = "ABCDEFGHIJKLMNOPQRST"

  func testInvitesAsPeoplePasteThem() throws {
    let i = try Invite(pasted: "hey! join my crew:\n  https://owls.example:9000/k7qf-9tmb-x4/\(tag)/  see you there")
    XCTAssertEqual(i, Invite(host: "owls.example", port: 9000, code: "K7QF-9TMB-X4", tag: tag))
    let six = Invite(host: "2001:db8::7", port: 9000, code: "K7QF-9TMB-X4", tag: tag)
    XCTAssertEqual(try Invite(pasted: six.line), six)
    XCTAssertEqual(six.url, "https://[2001:db8::7]:9000")
    for bad in ["", "K7QF-9TMB-X4", "owls.example/K7QF-9TMB-X4", "owls.example/K7QF-9TMB-X4/ABCDEF", "owls.example:99999/K7QF-9TMB-X4/" + tag, "ow ls/K7QF-9TMB-0O/" + tag] {
      XCTAssertThrowsError(try Invite(pasted: bad), bad)
    }
    XCTAssertThrowsError(try Invite(pasted: "owls.example/K7QF-9TMB-X4")) { XCTAssertTrue($0.localizedDescription.contains("whole line")) }
    for bad in ["", "owls.example:", "owls.example:abc", "owls!.example", ":8443", "-x"] { XCTAssertNil(Invite.parseAddress(bad), bad) }
  }

  func testFingerprint() {
    // 0xAA repeated: 10101 01010 10101 ... = V K V K ...
    XCTAssertEqual(Invite.tag(bytes: Array(repeating: 0xAA, count: 32)), "VKVKVKVKVKVKVKVKVKVK")
  }

  func testMatchFileKeepsWhatItDoesntKnow() throws {
    let root = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
    defer { try? FileManager.default.removeItem(at: root) }
    var s = Session.new(gameId: "lol", gameName: "League of Legends", in: root, at: Date(), build: "t", encoder: "h264_videotoolbox", width: 1920, height: 1080)
    s.raw["from_the_future"] = ["a": 1]
    try s.save()
    Session.edit(s.folder) { $0.mark("Marked", atMs: 9000); $0.mark("Marked", atMs: 4000) }
    let back = try XCTUnwrap(Session.load(s.folder))
    XCTAssertEqual(back.markers.map(\.timeMs), [4000, 9000])
    XCTAssertEqual(Set(back.markers.map(\.id)), ["m_0001", "m_0002"])
    XCTAssertNotNil(back.raw["from_the_future"])
    XCTAssertEqual(back.trackNames, ["Full mix", "Mic", "Discord", "Game"])
    XCTAssertEqual(Session.all(in: root).count, 1)
    FileManager.default.createFile(atPath: s.folder.appendingPathComponent(".deleted").path, contents: nil)  // Windows deleted it
    XCTAssertEqual(Session.all(in: root).count, 0)
  }

  func testWhatIsAGame() {
    XCTAssertTrue(Games.isGame(path: "/Applications/Chess.app", category: "public.app-category.board-games", bundleId: "x"))
    XCTAssertTrue(Games.isGame(path: "/Users/a/Library/Application Support/Steam/steamapps/common/Hades/Hades.app", category: nil, bundleId: "x"))
    XCTAssertFalse(Games.isGame(path: "/Applications/Steam.app", category: "public.app-category.games", bundleId: "com.valvesoftware.steam"))
    XCTAssertFalse(Games.isGame(path: "/Applications/Safari.app", category: "public.app-category.productivity", bundleId: "com.apple.Safari"))
    XCTAssertEqual(Games.slug("Deep Rock Galactic"), "deeprockgalactic")
  }

  func testMixerLinesUpAndFillsSilence() throws {
    let m = Mixer(inputs: 2)
    m.add(0, at: 0, [Float](repeating: 0.25, count: 200))         // frames 0..<100
    m.add(0, at: 105, [Float](repeating: 0.25, count: 200))       // 5 frames late: the same sound going on
    m.add(1, at: 5000, [Float](repeating: 0.5, count: 20))
    let (at, t) = try XCTUnwrap(m.take(upTo: 6000))
    XCTAssertEqual(at, 0)
    XCTAssertEqual(t.map(\.count), [12000, 12000, 12000])
    XCTAssertEqual(t[1][398], 0.25)
    XCTAssertEqual(t[1][400], 0)
    XCTAssertEqual(t[2][9999], 0)
    XCTAssertEqual(t[2][10000], 0.5)
    XCTAssertEqual(t[0][10000], 0.5)
    XCTAssertNil(m.take(upTo: 6000))
    XCTAssertLessThan(Mixer.soft(3), 1.0001)
  }
}

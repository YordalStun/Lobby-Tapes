import AVFoundation
import XCTest
@testable import LobbyCore
@testable import LobbyRecorder

/// A recording made of drawn pictures and tones: no screen or microphone needed.
final class FileTests: XCTestCase {
  static let dir = FileManager.default.temporaryDirectory.appendingPathComponent("lt-" + UUID().uuidString)
  override class func setUp() { try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true) }
  override class func tearDown() { try? FileManager.default.removeItem(at: dir) }

  func make(_ name: String, seconds: Int, hevc: Bool = false) async throws -> (URL, Int) {
    let file = Self.dir.appendingPathComponent(name), q = Quality(width: 1280, height: 720, fps: 30, hevc: hevc)
    let w = try MovieWriter(file, q, tracks: 4), m = Mixer(inputs: 3), t0 = CMTime(value: 123_456, timescale: 600)
    for i in 0..<seconds * 30 {
      var p: CVPixelBuffer?
      CVPixelBufferCreate(nil, 1280, 720, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange, [kCVPixelBufferIOSurfacePropertiesKey: [:] as CFDictionary] as CFDictionary, &p)
      let b = try XCTUnwrap(p)
      CVPixelBufferLockBaseAddress(b, [])
      memset(CVPixelBufferGetBaseAddressOfPlane(b, 0), Int32(40 + i % 160), CVPixelBufferGetBytesPerRowOfPlane(b, 0) * 720)
      memset(CVPixelBufferGetBaseAddressOfPlane(b, 1), 128, CVPixelBufferGetBytesPerRowOfPlane(b, 1) * 360)
      CVPixelBufferUnlockBaseAddress(b, [])
      w.picture(b, at: CMTimeAdd(t0, CMTime(value: CMTimeValue(i), timescale: 30)))
      for (k, hz) in [(0, 300.0), (2, 1200.0)] {  // a voice and a game, nobody on Discord
        let x = (0..<1600).flatMap { n -> [Float] in let v = Float(0.3 * sin(2 * .pi * hz * Double(i * 1600 + n) / 48000)); return [v, v] }
        m.add(k, at: i * 1600, x)
      }
      if let (at, t) = m.take(upTo: (i + 1) * 1600) { w.sound(t, at: at) }
      try await Task.sleep(nanoseconds: 8_000_000)
    }
    return (file, try await w.finish(at: CMTimeAdd(t0, CMTime(value: CMTimeValue(seconds), timescale: 1))))
  }

  /// How strong a tone is in a track.
  func tone(_ hz: Double, _ t: AVAssetTrack, _ a: AVAsset) throws -> Double {
    let r = try AVAssetReader(asset: a), o = AVAssetReaderTrackOutput(track: t, outputSettings: [AVFormatIDKey: kAudioFormatLinearPCM, AVLinearPCMIsFloatKey: true, AVLinearPCMBitDepthKey: 32,
                                                                                               AVLinearPCMIsNonInterleaved: false, AVNumberOfChannelsKey: 2, AVSampleRateKey: 48000])
    r.add(o)
    r.startReading()
    var x: [Float] = []
    while let b = o.copyNextSampleBuffer(), let d = CMSampleBufferGetDataBuffer(b) {
      var part = [Float](repeating: 0, count: CMBlockBufferGetDataLength(d) / 4)
      CMBlockBufferCopyDataBytes(d, atOffset: 0, dataLength: part.count * 4, destination: &part)
      x += part
    }
    let left = stride(from: 0, to: x.count, by: 2).map { x[$0] }  // as it is: mixing both sides into one makes it louder
    let mid = left.dropFirst(24000).prefix(24000)
    var s = 0.0, c = 0.0
    for (i, v) in mid.enumerated() { let w = 2 * .pi * hz * Double(i) / 48000; s += Double(v) * sin(w); c += Double(v) * cos(w) }
    return 2 * (s * s + c * c).squareRoot() / Double(max(1, mid.count))
  }

  func testRecordingHasEveryTrackWhereWindowsLooksForIt() async throws {
    for hevc in [false, true] {
      let (file, ms) = try await make(hevc ? "h265.mp4" : "h264.mp4", seconds: 3, hevc: hevc)
      XCTAssertEqual(Double(ms), 3000, accuracy: 60)
      let a = AVURLAsset(url: file), len = CMTimeGetSeconds(try await a.load(.duration))
      XCTAssertEqual(len, 3, accuracy: 0.15)
      let v = try await a.loadTracks(withMediaType: .video), s = try await a.loadTracks(withMediaType: .audio)
      XCTAssertEqual(v.count, 1)
      XCTAssertEqual(s.count, 4)
      let voice = try s.map { try tone(300, $0, a) }, game = try s.map { try tone(1200, $0, a) }
      print("voice \(voice) game \(game)")
      XCTAssertEqual(voice[0], 0.3, accuracy: 0.05)  // full mix: both
      XCTAssertEqual(game[0], 0.3, accuracy: 0.05)
      XCTAssertEqual(voice[1], 0.3, accuracy: 0.05)  // mic
      XCTAssertLessThan(game[1], 0.02)
      XCTAssertLessThan(voice[2] + game[2], 0.02)     // Discord: silent
      XCTAssertEqual(game[3], 0.3, accuracy: 0.05)   // game
      XCTAssertLessThan(voice[3], 0.02)
    }
  }

  func testClipAndCrewCopy() async throws {
    let (file, _) = try await make("long.mp4", seconds: 6)
    let clip = Self.dir.appendingPathComponent("clips/one.mp4"), copy = Self.dir.appendingPathComponent("copy.mp4")
    try await Videos.clip(file, fromMs: 2000, toMs: 5000, to: clip)
    let c = AVURLAsset(url: clip), n = try await c.loadTracks(withMediaType: .audio).count
    let cLong = try await c.load(.duration)
    XCTAssertEqual(CMTimeGetSeconds(cLong), 3, accuracy: 0.3)
    XCTAssertEqual(n, 4, "a clip has every sound track")
    // The mixer: no voice, the game at half. The picture is the same.
    let mixed = Self.dir.appendingPathComponent("clips/mixed.mp4")
    try await Videos.mixedClip(file, fromMs: 2000, toMs: 5000, volumes: [1: 0, 3: 0.5], to: mixed)
    let x = AVURLAsset(url: mixed), xLong = try await x.load(.duration), xs = try await x.loadTracks(withMediaType: .audio), xv = try await x.loadTracks(withMediaType: .video)
    XCTAssertEqual(CMTimeGetSeconds(xLong), 3, accuracy: 0.3)
    XCTAssertEqual(xs.count, 1)
    XCTAssertEqual(xv.count, 1)
    let voice = try tone(300, xs[0], x), game = try tone(1200, xs[0], x)
    XCTAssertLessThan(voice, 0.01)
    XCTAssertEqual(game, 0.15, accuracy: 0.03)
    let still = await Videos.thumbnail(mixed, atMs: 1500)
    XCTAssertNotNil(still)
    try await Videos.crewCopy(file, to: copy)
    let k = AVURLAsset(url: copy), v = try await k.loadTracks(withMediaType: .video)
    let kLong = try await k.load(.duration)
    XCTAssertEqual(CMTimeGetSeconds(kLong), 6, accuracy: 0.3)
    let size = try await v[0].load(.naturalSize), fps = try await v[0].load(.nominalFrameRate)
    XCTAssertEqual(size.height, 720)
    XCTAssertEqual(fps, 30, accuracy: 1)
    let thumb = await Videos.thumbnail(file, atMs: 1000)
    XCTAssertNotNil(thumb)
  }
}

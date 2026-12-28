import AppKit
import AVFoundation
import LobbyCore

public enum Videos {
  static func export(_ a: AVAsset, _ preset: String, to file: URL, range: CMTimeRange? = nil, _ set: (AVAssetExportSession) -> Void = { _ in }) async throws {
    guard let e = AVAssetExportSession(asset: a, presetName: preset) else { throw Say("This Mac can't make that video.") }
    try FileManager.default.createDirectory(at: file.deletingLastPathComponent(), withIntermediateDirectories: true)
    try? FileManager.default.removeItem(at: file)
    e.outputURL = file
    e.outputFileType = .mp4
    if let range { e.timeRange = range }
    set(e)
    await e.export()
    if e.status != .completed { throw e.error ?? Say("The video couldn't be made.") }
  }

  /// A clip, cut without making it worse. It has every sound track.
  public static func clip(_ video: URL, fromMs: Int, toMs: Int, to file: URL) async throws {
    let a = AVURLAsset(url: video), len = try await a.load(.duration)
    let r = CMTimeRange(start: CMTime(value: CMTimeValue(max(0, fromMs)), timescale: 1000), end: CMTimeMinimum(len, CMTime(value: CMTimeValue(toMs), timescale: 1000)))
    try await export(a, AVAssetExportPresetPassthrough, to: file, range: r)
  }

  /// The small copy friends watch: 720p at 30, with the full mix. About what Windows sends (2.5 Mbit/s).
  public static func crewCopy(_ video: URL, to file: URL) async throws {
    let a = AVURLAsset(url: video), len = try await a.load(.duration)
    let c = AVMutableComposition(), all = CMTimeRange(start: .zero, duration: len)
    guard let v = try await a.loadTracks(withMediaType: .video).first, let vt = c.addMutableTrack(withMediaType: .video, preferredTrackID: kCMPersistentTrackID_Invalid) else { throw Say("There's no video in it.") }
    try vt.insertTimeRange(all, of: v, at: .zero)
    if let s = try await a.loadTracks(withMediaType: .audio).first, let st = c.addMutableTrack(withMediaType: .audio, preferredTrackID: kCMPersistentTrackID_Invalid) {
      try st.insertTimeRange(all, of: s, at: .zero)
    }
    let how = try await AVMutableVideoComposition.videoComposition(withPropertiesOf: c)
    how.frameDuration = CMTime(value: 1, timescale: 30)
    try await export(c, AVAssetExportPreset1280x720, to: file) {
      $0.videoComposition = how
      $0.shouldOptimizeForNetworkUse = true
      $0.fileLengthLimit = Int64(CMTimeGetSeconds(len) * 2_700_000 / 8) + 500_000
    }
  }

  public static func thumbnail(_ video: URL, atMs ms: Int) async -> CGImage? {
    let g = AVAssetImageGenerator(asset: AVURLAsset(url: video))
    g.appliesPreferredTrackTransform = true
    g.maximumSize = CGSize(width: 640, height: 360)
    return try? await g.image(at: CMTime(value: CMTimeValue(ms), timescale: 1000)).image
  }

  /// A recording a crash or power cut broke off: what's in the file counts.
  public static func recover(_ root: URL) async {
    for s in Session.all(in: root) where s.state == "recording" {
      guard let v = s.video, let len = try? await AVURLAsset(url: v).load(.duration) else { continue }
      Session.edit(s.folder) { $0.finish(durationMs: Int(CMTimeGetSeconds(len) * 1000), at: Date(), state: "recovered") }
    }
  }
}

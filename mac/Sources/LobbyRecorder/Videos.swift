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

extension Videos {
  /// A clip with its sound mixed the way you set it: `volumes` says how loud each sound track is (by its place in the file).
  /// The picture is copied as it is.
  public static func mixedClip(_ video: URL, fromMs: Int, toMs: Int, volumes: [Int: Float], to file: URL) async throws {
    let a = AVURLAsset(url: video), len = try await a.load(.duration)
    let start = CMTime(value: CMTimeValue(max(0, fromMs)), timescale: 1000), end = CMTimeMinimum(len, CMTime(value: CMTimeValue(toMs), timescale: 1000))
    guard let v = try await a.loadTracks(withMediaType: .video).first, let shape = try await v.load(.formatDescriptions).first else { throw Say("There's no video in it.") }
    let sound = try await a.loadTracks(withMediaType: .audio).enumerated().filter { (volumes[$0.offset] ?? 0) > 0.001 }
    try FileManager.default.createDirectory(at: file.deletingLastPathComponent(), withIntermediateDirectories: true)
    try? FileManager.default.removeItem(at: file)

    let r = try AVAssetReader(asset: a), w = try AVAssetWriter(outputURL: file, fileType: .mp4)
    r.timeRange = CMTimeRange(start: start, end: end)
    let vo = AVAssetReaderTrackOutput(track: v, outputSettings: nil)
    vo.alwaysCopiesSampleData = false
    let vi = AVAssetWriterInput(mediaType: .video, outputSettings: nil, sourceFormatHint: shape)
    vi.expectsMediaDataInRealTime = false
    r.add(vo)
    w.add(vi)
    var pairs: [(AVAssetReaderOutput, AVAssetWriterInput, Bool)] = [(vo, vi, false)]
    if !sound.isEmpty {
      let ao = AVAssetReaderAudioMixOutput(audioTracks: sound.map(\.element), audioSettings: [
        AVFormatIDKey: kAudioFormatLinearPCM, AVLinearPCMIsFloatKey: true, AVLinearPCMBitDepthKey: 32, AVLinearPCMIsNonInterleaved: false, AVNumberOfChannelsKey: 2, AVSampleRateKey: Mixer.rate])
      let mix = AVMutableAudioMix()
      mix.inputParameters = sound.map { let p = AVMutableAudioMixInputParameters(track: $0.element); p.setVolume(volumes[$0.offset] ?? 0, at: .zero); return p }
      ao.audioMix = mix
      let ai = AVAssetWriterInput(mediaType: .audio, outputSettings: [AVFormatIDKey: kAudioFormatMPEG4AAC, AVSampleRateKey: Mixer.rate, AVNumberOfChannelsKey: 2, AVEncoderBitRateKey: 192_000])
      r.add(ao)
      w.add(ai)
      pairs.append((ao, ai, true))
    }
    guard r.startReading() else { throw r.error ?? Say("The recording couldn't be read.") }
    guard w.startWriting() else { throw w.error ?? Say("The clip couldn't be started.") }
    w.startSession(atSourceTime: start)
    await withTaskGroup(of: Void.self) { g in
      for (n, (o, i, pcm)) in pairs.enumerated() {
        g.addTask {
          await withCheckedContinuation { (c: CheckedContinuation<Void, Never>) in
            var over = false
            i.requestMediaDataWhenReady(on: DispatchQueue(label: "lobbytapes.clip.\(n)")) {
              while !over && i.isReadyForMoreMediaData {
                if let b = o.copyNextSampleBuffer() {
                  if pcm { soften(b) }
                  if i.append(b) { continue }
                }
                over = true
                i.markAsFinished()
                c.resume()
              }
            }
          }
        }
      }
    }
    if r.status == .failed { w.cancelWriting(); throw r.error ?? Say("The recording couldn't be read.") }
    w.endSession(atSourceTime: end)
    await w.finishWriting()
    if w.status != .completed { throw w.error ?? Say("The clip couldn't be made.") }
  }
  // Loud together goes round at the top instead of crackling, as in the full mix.
  private static func soften(_ b: CMSampleBuffer) {
    guard let d = CMSampleBufferGetDataBuffer(b) else { return }
    var n = 0, p: UnsafeMutablePointer<CChar>?
    guard CMBlockBufferGetDataPointer(d, atOffset: 0, lengthAtOffsetOut: &n, totalLengthOut: nil, dataPointerOut: &p) == noErr, let p else { return }
    p.withMemoryRebound(to: Float.self, capacity: n / 4) { x in for i in 0..<n / 4 { x[i] = Mixer.soft(x[i]) } }
  }
}

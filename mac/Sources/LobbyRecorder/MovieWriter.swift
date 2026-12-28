import AVFoundation
import LobbyCore

public struct Quality {
  public var width: Int, height: Int
  public var fps = 60
  public var kbps = 0        // 0 = from the size, as on Windows ("balanced")
  public var hevc = false
  public init(width: Int, height: Int, fps: Int = 60, kbps: Int = 0, hevc: Bool = false) {
    self.width = width & ~1; self.height = height & ~1; self.fps = fps; self.kbps = kbps; self.hevc = hevc
  }
  public var bitrate: Int {
    if kbps > 0 { return kbps * 1000 }
    let k = min(max(Double(width * height * fps) * 0.10 / 1000, 2500), 80_000)
    return Int(k / 500 + 0.5) * 500 * 1000
  }
}

/// Writes one recording: the picture, then the sound tracks in the order Windows has them. The file is written in
/// pieces, so after a crash everything but the last seconds is there.
public final class MovieWriter {
  private let writer: AVAssetWriter
  private let video: AVAssetWriterInput
  private let audio: [AVAssetWriterInput]
  private let adaptor: AVAssetWriterInputPixelBufferAdaptor
  private var waiting: [[CMSampleBuffer]]  // sound the file wasn't ready for yet
  private let format: CMAudioFormatDescription
  private let q = DispatchQueue(label: "lobbytapes.writer")
  private var zero: CMTime?
  private var lastPts = CMTime.negativeInfinity
  private var lastPicture: CVPixelBuffer?
  public private(set) var dropped = 0

  public init(_ file: URL, _ quality: Quality, tracks: Int) throws {
    writer = try AVAssetWriter(outputURL: file, fileType: .mp4)
    writer.movieFragmentInterval = CMTime(seconds: 2, preferredTimescale: 600)
    var how: [String: Any] = [AVVideoAverageBitRateKey: quality.bitrate, AVVideoExpectedSourceFrameRateKey: quality.fps,
                              AVVideoMaxKeyFrameIntervalKey: quality.fps * 2, AVVideoAllowFrameReorderingKey: false]
    if !quality.hevc { how[AVVideoProfileLevelKey] = AVVideoProfileLevelH264HighAutoLevel }
    video = AVAssetWriterInput(mediaType: .video, outputSettings: [
      AVVideoCodecKey: quality.hevc ? AVVideoCodecType.hevc : AVVideoCodecType.h264, AVVideoWidthKey: quality.width, AVVideoHeightKey: quality.height,
      AVVideoCompressionPropertiesKey: how,
      AVVideoColorPropertiesKey: [AVVideoColorPrimariesKey: AVVideoColorPrimaries_ITU_R_709_2, AVVideoTransferFunctionKey: AVVideoTransferFunction_ITU_R_709_2,
                                  AVVideoYCbCrMatrixKey: AVVideoYCbCrMatrix_ITU_R_709_2],
    ])
    video.expectsMediaDataInRealTime = true
    adaptor = AVAssetWriterInputPixelBufferAdaptor(assetWriterInput: video, sourcePixelBufferAttributes: nil)
    audio = (0..<tracks).map { _ in
      let i = AVAssetWriterInput(mediaType: .audio, outputSettings: [AVFormatIDKey: kAudioFormatMPEG4AAC, AVSampleRateKey: Mixer.rate,
                                                                     AVNumberOfChannelsKey: Mixer.channels, AVEncoderBitRateKey: 192_000])
      i.expectsMediaDataInRealTime = true
      return i
    }
    waiting = Array(repeating: [], count: tracks)
    var d = AudioStreamBasicDescription(mSampleRate: Mixer.rate, mFormatID: kAudioFormatLinearPCM, mFormatFlags: kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked,
                                        mBytesPerPacket: 8, mFramesPerPacket: 1, mBytesPerFrame: 8, mChannelsPerFrame: 2, mBitsPerChannel: 32, mReserved: 0)
    var f: CMAudioFormatDescription?
    CMAudioFormatDescriptionCreate(allocator: nil, asbd: &d, layoutSize: 0, layout: nil, magicCookieSize: 0, magicCookie: nil, extensions: nil, formatDescriptionOut: &f)
    guard let f else { throw Say("Couldn't set up the sound.") }
    format = f
    writer.add(video)
    audio.forEach(writer.add)
    // One is heard at a time: the full mix, unless someone picks another. Else a player adds them all up.
    if tracks > 1 {
      let g = AVAssetWriterInputGroup(inputs: audio, defaultInput: audio[0])
      if writer.canAdd(g) { writer.add(g) }
    }
    guard writer.startWriting() else { throw writer.error ?? Say("Couldn't start the file.") }
  }

  /// Where the recording begins on this Mac's clock: its first picture.
  public var start: CMTime? { q.sync { zero } }

  public func picture(_ p: CVPixelBuffer, at pts: CMTime) {
    q.async { [self] in
      if zero == nil {
        zero = pts
        writer.startSession(atSourceTime: .zero)
      }
      put(p, CMTimeSubtract(pts, zero!))
    }
  }
  private func put(_ p: CVPixelBuffer, _ t: CMTime) {
    guard writer.status == .writing, t > lastPts else { return }
    guard video.isReadyForMoreMediaData, adaptor.append(p, withPresentationTime: t) else { dropped += 1; return }
    lastPts = t
    lastPicture = p
  }

  public func sound(_ tracks: [[Float]], at frame: Int) {
    q.async { [self] in
      guard zero != nil else { return }
      for (i, pcm) in tracks.enumerated() where i < audio.count {
        if let b = buffer(pcm, frame) { waiting[i].append(b) }
      }
      drain()
    }
  }
  private func drain() {
    guard writer.status == .writing else { return }
    for i in audio.indices {
      while let b = waiting[i].first, audio[i].isReadyForMoreMediaData {
        if !audio[i].append(b) { return }
        waiting[i].removeFirst()
      }
    }
  }
  private func buffer(_ pcm: [Float], _ frame: Int) -> CMSampleBuffer? {
    let bytes = pcm.count * 4
    guard bytes > 0 else { return nil }
    var block: CMBlockBuffer?
    guard CMBlockBufferCreateWithMemoryBlock(allocator: nil, memoryBlock: nil, blockLength: bytes, blockAllocator: nil, customBlockSource: nil, offsetToData: 0,
                                             dataLength: bytes, flags: kCMBlockBufferAssureMemoryNowFlag, blockBufferOut: &block) == noErr, let block else { return nil }
    _ = pcm.withUnsafeBytes { CMBlockBufferReplaceDataBytes(with: $0.baseAddress!, blockBuffer: block, offsetIntoDestination: 0, dataLength: bytes) }
    var out: CMSampleBuffer?
    CMAudioSampleBufferCreateReadyWithPacketDescriptions(allocator: nil, dataBuffer: block, formatDescription: format, sampleCount: pcm.count / 2,
                                                         presentationTimeStamp: CMTime(value: CMTimeValue(frame), timescale: CMTimeScale(Mixer.rate)),
                                                         packetDescriptions: nil, sampleBufferOut: &out)
    return out
  }

  /// Ends the file at `end` (this Mac's clock). Returns how long it became, in ms.
  public func finish(at end: CMTime) async throws -> Int {
    let length: CMTime = await withCheckedContinuation { c in
      q.async { [self] in
        guard let zero else { return c.resume(returning: .zero) }
        let t = CMTimeSubtract(end, zero)
        // A game that stood still sent no pictures: the last one lasts until the end.
        if let p = lastPicture, CMTimeGetSeconds(CMTimeSubtract(t, lastPts)) > 0.05 { put(p, t) }
        for _ in 0..<200 where waiting.contains(where: { !$0.isEmpty }) { drain(); usleep(10_000) }
        video.markAsFinished()
        audio.forEach { $0.markAsFinished() }
        c.resume(returning: CMTimeMaximum(t, lastPts))
      }
    }
    guard writer.status == .writing, length > .zero else {
      writer.cancelWriting()
      throw writer.error ?? Say("Nothing was recorded.")
    }
    await writer.finishWriting()
    if writer.status != .completed { throw writer.error ?? Say("The file couldn't be finished.") }
    return Int(CMTimeGetSeconds(length) * 1000)
  }
}

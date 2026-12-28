import AVFoundation
import LobbyCore
import ScreenCaptureKit

/// Turns whatever a Mac gives us into 48 kHz stereo.
final class SoundIn {
  private var from: AVAudioFormat?
  private var conv: AVAudioConverter?
  private let to = AVAudioFormat(commonFormat: .pcmFormatFloat32, sampleRate: Mixer.rate, channels: 2, interleaved: true)!

  func read(_ b: CMSampleBuffer) -> [Float]? {
    guard let d = CMSampleBufferGetFormatDescription(b), CMSampleBufferGetNumSamples(b) > 0 else { return nil }
    let f = AVAudioFormat(cmAudioFormatDescription: d), n = AVAudioFrameCount(CMSampleBufferGetNumSamples(b))
    guard let pcm = AVAudioPCMBuffer(pcmFormat: f, frameCapacity: n) else { return nil }
    pcm.frameLength = n
    guard CMSampleBufferCopyPCMDataIntoAudioBufferList(b, at: 0, frameCount: Int32(n), into: pcm.mutableAudioBufferList) == noErr else { return nil }
    return convert(pcm)
  }
  func convert(_ pcm: AVAudioPCMBuffer) -> [Float]? {
    if from != pcm.format {
      from = pcm.format
      conv = AVAudioConverter(from: pcm.format, to: to)
      if pcm.format.channelCount == 1 { conv?.channelMap = [0, 0] }  // your voice on both sides
    }
    guard let conv, let out = AVAudioPCMBuffer(pcmFormat: to, frameCapacity: AVAudioFrameCount(Double(pcm.frameLength) * Mixer.rate / pcm.format.sampleRate) + 64) else { return nil }
    var given = false
    var err: NSError?
    conv.convert(to: out, error: &err) { _, status in
      if given { status.pointee = .noDataNow; return nil }
      given = true
      status.pointee = .haveData
      return pcm
    }
    guard err == nil, out.frameLength > 0, let p = out.floatChannelData?[0] else { return nil }
    return Array(UnsafeBufferPointer(start: p, count: Int(out.frameLength) * 2))
  }
}

/// Records one game: its window, its own sound, Discord and your microphone.
public final class ScreenRecorder: NSObject, SCStreamOutput, SCStreamDelegate, AVCaptureAudioDataOutputSampleBufferDelegate {
  enum In: Int { case mic, discord, game }  // the order of Session.tracks after the full mix

  public private(set) var session: Session
  public var onStopped: ((Error?) -> Void)?  // the game closed its window, or the Mac stopped it
  private let writer: MovieWriter
  private let mixer = Mixer(inputs: 3)
  private var streams: [SCStream] = []
  private var discord: SCStream?
  private let mic = AVCaptureSession()
  private let sounds = [SoundIn(), SoundIn(), SoundIn()]
  private let pictures = DispatchQueue(label: "lobbytapes.pictures", qos: .userInteractive)
  private let listening = DispatchQueue(label: "lobbytapes.sound", qos: .userInitiated)
  private var pump: DispatchSourceTimer?
  private var ended = false

  public struct Options {
    public var fps = 60, kbps = 0, maxHeight = 0
    public var hevc = false, mic = true
    public init() {}
  }

  public static func allowed() -> Bool { CGPreflightScreenCaptureAccess() }
  @discardableResult public static func ask() -> Bool { CGRequestScreenCaptureAccess() }

  /// The largest window of a running app.
  static func window(of pid: pid_t, in c: SCShareableContent) -> SCWindow? {
    c.windows.filter { $0.owningApplication?.processID == pid && $0.windowLayer == 0 && $0.frame.width >= 320 && $0.frame.height >= 240 }
      .max { $0.frame.width * $0.frame.height < $1.frame.width * $1.frame.height }
  }

  public static func start(pid: pid_t, gameId: String, gameName: String, root: URL, build: String, options: Options) async throws -> ScreenRecorder {
    guard allowed() else { throw Say("Lobby Tapes isn't allowed to record the screen yet. Switch it on in System Settings, Privacy & Security, Screen Recording, and open Lobby Tapes again.") }
    let c = try await SCShareableContent.excludingDesktopWindows(true, onScreenWindowsOnly: true)
    guard let w = window(of: pid, in: c) else { throw Say("\(gameName) has no window to record yet.") }
    let scale = await MainActor.run { NSScreen.screens.map(\.backingScaleFactor).max() ?? 2 }
    var width = Double(w.frame.width) * scale, height = Double(w.frame.height) * scale
    let most = options.maxHeight > 0 ? Double(options.maxHeight) : 2160
    if height > most { width *= most / height; height = most }
    let q = Quality(width: Int(width), height: Int(height), fps: options.fps, kbps: options.kbps, hevc: options.hevc)
    let s = Session.new(gameId: gameId, gameName: gameName, in: root, at: Date(), build: build, encoder: options.hevc ? "hevc_videotoolbox" : "h264_videotoolbox", width: q.width, height: q.height)
    try s.save()
    do {
      let r = try ScreenRecorder(s, q)
      try await r.begin(w, c, q, options)
      return r
    } catch {
      try? FileManager.default.removeItem(at: s.folder)  // made just now, there's nothing in it
      throw error
    }
  }

  private init(_ s: Session, _ q: Quality) throws {
    session = s
    writer = try MovieWriter(s.folder.appendingPathComponent("recording.mp4"), q, tracks: Session.tracks.count)
    super.init()
  }

  private func begin(_ w: SCWindow, _ c: SCShareableContent, _ q: Quality, _ o: Options) async throws {
    let conf = SCStreamConfiguration()
    conf.width = q.width
    conf.height = q.height
    conf.minimumFrameInterval = CMTime(value: 1, timescale: CMTimeScale(q.fps))
    conf.pixelFormat = kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange
    conf.colorSpaceName = CGColorSpace.itur_709
    conf.showsCursor = true
    conf.scalesToFit = true
    conf.queueDepth = 6
    conf.capturesAudio = true
    conf.sampleRate = Int(Mixer.rate)
    conf.channelCount = 2
    let main = SCStream(filter: SCContentFilter(desktopIndependentWindow: w), configuration: conf, delegate: self)
    try main.addStreamOutput(self, type: .screen, sampleHandlerQueue: pictures)
    try main.addStreamOutput(self, type: .audio, sampleHandlerQueue: listening)
    // Discord's own sound: a second stream whose picture is thrown away.
    if let app = c.applications.first(where: { $0.bundleIdentifier.lowercased().hasPrefix("com.hnc.discord") }), let screen = c.displays.first {
      let small = SCStreamConfiguration()
      small.width = 2
      small.height = 2
      small.minimumFrameInterval = CMTime(value: 1, timescale: 1)
      small.capturesAudio = true
      small.sampleRate = Int(Mixer.rate)
      small.channelCount = 2
      let d = SCStream(filter: SCContentFilter(display: screen, including: [app], exceptingWindows: []), configuration: small, delegate: nil)
      try d.addStreamOutput(self, type: .audio, sampleHandlerQueue: listening)
      discord = d
    }
    if o.mic { startMic() }
    try await main.startCapture()
    streams = [main]
    if let discord { do { try await discord.startCapture(); streams.append(discord) } catch { self.discord = nil } }
    let t = DispatchSource.makeTimerSource(queue: listening)
    t.schedule(deadline: .now() + 0.2, repeating: 0.1)
    t.setEventHandler { [weak self] in self?.pour(CMClockGetTime(CMClockGetHostTimeClock()), late: 0.4) }
    t.resume()
    pump = t
  }

  private func startMic() {
    guard let d = AVCaptureDevice.default(for: .audio), let i = try? AVCaptureDeviceInput(device: d), mic.canAddInput(i) else { return }
    let o = AVCaptureAudioDataOutput()
    o.setSampleBufferDelegate(self, queue: listening)
    mic.addInput(i)
    if mic.canAddOutput(o) { mic.addOutput(o) }
    listening.async { [mic] in mic.startRunning() }
  }

  // Gives the file all sound up to a moment ago: what's on its way still has time to come in.
  private func pour(_ now: CMTime, late: Double) {
    guard let zero = writer.start else { return }
    let upTo = Int((CMTimeGetSeconds(CMTimeSubtract(now, zero)) - late) * Mixer.rate)
    if let (at, tracks) = mixer.take(upTo: upTo) { writer.sound(tracks, at: at) }
  }
  private func hear(_ b: CMSampleBuffer, _ from: In) {
    guard let zero = writer.start, let pcm = sounds[from.rawValue].read(b) else { return }
    var at = Int((CMTimeGetSeconds(CMTimeSubtract(CMSampleBufferGetPresentationTimeStamp(b), zero)) * Mixer.rate).rounded()), x = pcm
    if at < 0 {  // from before the first picture
      let skip = min(-at, x.count / 2)
      x.removeFirst(skip * 2)
      at += skip
    }
    if at >= 0 && !x.isEmpty { mixer.add(from.rawValue, at: at, x) }
  }

  public func stream(_ s: SCStream, didOutputSampleBuffer b: CMSampleBuffer, of type: SCStreamOutputType) {
    guard b.isValid else { return }
    if type == .audio { return hear(b, s === discord ? .discord : .game) }
    guard type == .screen, s !== discord, let p = CMSampleBufferGetImageBuffer(b),
          let info = (CMSampleBufferGetSampleAttachmentsArray(b, createIfNecessary: false) as? [[SCStreamFrameInfo: Any]])?.first,
          let status = info[.status] as? Int, status == SCFrameStatus.complete.rawValue else { return }
    writer.picture(p, at: CMSampleBufferGetPresentationTimeStamp(b))
  }
  public func captureOutput(_ o: AVCaptureOutput, didOutput b: CMSampleBuffer, from c: AVCaptureConnection) {
    // The microphone has a clock of its own.
    guard let clock = mic.synchronizationClock else { return hear(b, .mic) }
    let t = CMSyncConvertTime(CMSampleBufferGetPresentationTimeStamp(b), from: clock, to: CMClockGetHostTimeClock())
    var timing = CMSampleTimingInfo(duration: CMSampleBufferGetDuration(b), presentationTimeStamp: t, decodeTimeStamp: .invalid), out: CMSampleBuffer?
    timing.duration = CMTime(value: 1, timescale: CMTimeScale(CMSampleBufferGetFormatDescription(b).flatMap { CMAudioFormatDescriptionGetStreamBasicDescription($0)?.pointee.mSampleRate } ?? Mixer.rate))
    CMSampleBufferCreateCopyWithNewTiming(allocator: nil, sampleBuffer: b, sampleTimingEntryCount: 1, sampleTimingArray: &timing, sampleBufferOut: &out)
    hear(out ?? b, .mic)
  }
  public func stream(_ s: SCStream, didStopWithError e: Error) { onStopped?(e) }

  public var elapsedMs: Int { writer.start.map { Int(CMTimeGetSeconds(CMTimeSubtract(CMClockGetTime(CMClockGetHostTimeClock()), $0)) * 1000) } ?? 0 }
  public func mark(_ label: String = "Marked") {
    let ms = elapsedMs
    if let s = Session.edit(session.folder, { $0.mark(label, atMs: ms) }) { session = s }
  }

  @discardableResult
  public func stop() async throws -> Session {
    if ended { return session }
    ended = true
    let end = CMClockGetTime(CMClockGetHostTimeClock())
    for s in streams { try? await s.stopCapture() }
    pump?.cancel()
    await withCheckedContinuation { (c: CheckedContinuation<Void, Never>) in
      listening.async { [self] in
        if mic.isRunning { mic.stopRunning() }
        pour(end, late: 0)
        c.resume()
      }
    }
    let ms = try await writer.finish(at: end)
    if let s = Session.edit(session.folder, { $0.finish(durationMs: ms, at: Date()) }) { session = s }
    return session
  }
}

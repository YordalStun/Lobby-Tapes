import Foundation

/// Lines up sound from several places on one clock and mixes it. Everything is 48 kHz stereo, positions are
/// frames since the recording began. Every track comes out as long as the others, silent where nothing came in.
public final class Mixer {
  public static let rate = 48_000.0
  public static let channels = 2

  private struct Line {
    var base = 0             // the frame pcm starts at
    var pcm: [Float] = []
    var end: Int { base + pcm.count / Mixer.channels }
    // Clocks wobble a little. A gap smaller than this is the same sound going on, not silence in between.
    static let wobble = Int(Mixer.rate / 50)

    mutating func add(_ at: Int, _ x: [Float]) {
      var from = at, skip = 0
      if !pcm.isEmpty && abs(at - end) <= Line.wobble { from = end }
      if from < end { skip = end - from }  // that part is here already
      if from > end { pcm.append(contentsOf: repeatElement(0, count: (from - end) * Mixer.channels)) }
      if skip * Mixer.channels < x.count { pcm.append(contentsOf: x[(skip * Mixer.channels)...]) }
    }
    mutating func take(_ frames: Int) -> [Float] {
      let n = frames * Mixer.channels, have = min(n, pcm.count)
      var out = Array(pcm[0..<have])
      out.append(contentsOf: repeatElement(0, count: n - have))
      pcm.removeFirst(have)
      base += frames
      return out
    }
  }
  private var lines: [Line]
  private let lock = NSLock()
  private(set) var done = 0  // frames given out

  public init(inputs: Int) { lines = Array(repeating: Line(), count: inputs) }

  public func add(_ input: Int, at frame: Int, _ pcm: [Float]) {
    lock.lock()
    defer { lock.unlock() }
    lines[input].add(frame, pcm)
  }

  /// Everything up to `frame`: the full mix first, then each input on its own.
  public func take(upTo frame: Int) -> (at: Int, tracks: [[Float]])? {
    lock.lock()
    defer { lock.unlock() }
    let n = frame - done
    guard n > 0 else { return nil }
    let each = lines.indices.map { lines[$0].take(n) }
    var mix = [Float](repeating: 0, count: n * Mixer.channels)
    for t in each { for i in 0..<mix.count { mix[i] += t[i] } }
    for i in 0..<mix.count { mix[i] = Mixer.soft(mix[i]) }
    let at = done
    done = frame
    return (at, [mix] + each)
  }

  /// Loud together goes round at the top instead of crackling.
  static func soft(_ x: Float) -> Float {
    let a = abs(x)
    if a <= 0.8 { return x }
    let y = 0.8 + 0.2 * tanh((a - 0.8) / 0.2)
    return x < 0 ? -y : y
  }
}

import AVFoundation
import LobbyCore
import LobbyRecorder
import SwiftUI

/// The player's place in time, told to the screen while it plays.
@MainActor
final class Playing: ObservableObject {
  let player = AVPlayer()
  @Published var now = 0.0
  @Published var on = false
  var until: Double?
  private var seen: Any?
  private var file: URL?
  init() {
    player.actionAtItemEnd = .pause
    seen = player.addPeriodicTimeObserver(forInterval: CMTime(value: 1, timescale: 30), queue: .main) { [weak self] t in
      MainActor.assumeIsolated {
        guard let self else { return }
        self.now = max(0, CMTimeGetSeconds(t))
        self.on = self.player.rate > 0
        if let u = self.until, self.now >= u { self.until = nil; self.player.pause(); self.on = false }
      }
    }
  }
  func open(_ u: URL, track: Int) {
    if file != u { file = u; player.replaceCurrentItem(with: AVPlayerItem(url: u)) }
    Task {
      guard let i = player.currentItem else { return }
      _ = try? await i.asset.load(.tracks)
      for _ in 0..<40 where i.tracks.isEmpty { try? await Task.sleep(nanoseconds: 50_000_000) }
      hear(track)
    }
  }
  func hear(_ n: Int) {  // one track at a time, else they're all heard together
    let sound = player.currentItem?.tracks.filter { $0.assetTrack?.mediaType == .audio } ?? []
    for (i, t) in sound.enumerated() { t.isEnabled = i == n }
  }
  /// All these tracks together, each as loud as you like: the clip editor.
  func mix(_ v: [Int: Float]) {
    guard let i = player.currentItem else { return }
    let sound = i.tracks.filter { $0.assetTrack?.mediaType == .audio }, m = AVMutableAudioMix()
    m.inputParameters = sound.enumerated().compactMap { n, t in
      t.isEnabled = v[n] != nil
      guard let a = t.assetTrack else { return nil }
      let p = AVMutableAudioMixInputParameters(track: a)
      p.setVolume(v[n] ?? 0, at: .zero)
      return p
    }
    i.audioMix = m
  }
  func noMix(_ track: Int) { player.currentItem?.audioMix = nil; hear(track) }
  func toggle() { until = nil; if player.rate > 0 { player.pause(); on = false } else { player.play(); on = true } }
  func seek(_ s: Double) { now = max(0, s); player.seek(to: CMTime(seconds: max(0, s), preferredTimescale: 600), toleranceBefore: CMTime(value: 1, timescale: 20), toleranceAfter: CMTime(value: 1, timescale: 20)) }
  func close() { player.pause(); player.replaceCurrentItem(with: nil); file = nil; on = false }
}

struct MatchPage: View {
  @EnvironmentObject var m: Model
  @EnvironmentObject var nav: Nav
  let s: Session
  @StateObject var p = Playing()
  @State var track = 0
  @State var a = 0.0
  @State var b = 30.0
  @State var sure = false
  @State var big = false
  @State var loud: [Int: Float] = [:]  // the mixer: what isn't in it is at full
  @State var off: Set<Int> = []
  /// Each sound by itself. The full mix and "Everything but your mic" have the others in them, so they'd be heard twice.
  var faders: [Int] {
    let t = (s.raw["tracks"] as? [Json] ?? []).map { $0["source"] as? String ?? "" }, own = t.indices.filter { !["mix", "speakers"].contains(t[$0]) }
    return own.isEmpty ? Array(t.indices.prefix(1)) : own
  }
  /// "Rest of system" has Discord in it, so it starts silent, as on Windows.
  func rest(_ n: Int) -> Bool { ((s.raw["tracks"] as? [Json] ?? [])[n]["source"] as? String) == "system" }
  var volumes: [Int: Float] { Dictionary(uniqueKeysWithValues: faders.map { ($0, off.contains($0) ? 0 : loud[$0] ?? (rest($0) ? 0 : 1)) }) }
  var total: Double { max(1, Double(s.durationMs) / 1000) }

  var body: some View {
    VStack(alignment: .leading, spacing: 14) {
      HStack(alignment: .firstTextBaseline) {
        Button(nav.clipping ? "\u{2039}  Back to the recording" : "\u{2039}  \(s.gameName)") { if nav.clipping { withAnimation { nav.clipping = false } } else { nav.go(.init(place: .game, game: s.gameId)) } }.buttonStyle(Link())
        Spacer()
        if nav.clipping { Text("Make a clip").font(.system(size: 17, weight: .bold)); Spacer(); Text("\(s.gameName), \(when(s.started))").foregroundStyle(muted) }
      }
      HStack(alignment: .top, spacing: 18) {
        VStack(alignment: .leading, spacing: 12) {
          if !nav.clipping && !big {
            VStack(alignment: .leading, spacing: 2) { Text(s.gameName).font(.system(size: 26, weight: .bold)); Text("\(when(s.started)) \u{00B7} \(length(s.durationMs))").font(.system(size: 13)).foregroundStyle(muted) }
          }
          video
          Timeline(s: s, now: p.now, total: total, clip: nav.clipping ? (a, b) : nil) { p.seek($0) }
          controls
          if nav.clipping { ClipStrip(s: s, now: p.now, total: total, a: $a, b: $b) { p.seek($0) }; save }
        }
        if nav.clipping { MixerPanel(names: s.trackNames, faders: faders, volumes: volumes, loud: $loud, off: $off).frame(width: CGFloat(max(2, faders.count)) * 84 + 28) }
        else if !big { side.frame(width: 300) }
      }
    }.padding(24).frame(maxHeight: .infinity, alignment: .top)
      .onAppear { if let v = s.video, !Demo.on { p.open(v, track: track) } }
      .onDisappear { p.close(); m.watching = false }
      .onChange(of: p.on) { m.watching = $0 }
      .onChange(of: volumes) { if nav.clipping { p.mix($0) } }
      .onChange(of: nav.clipping) { if $0 { p.mix(volumes) } else { p.noMix(track) } }
      .confirmationDialog("Delete this \(s.gameName) recording?", isPresented: $sure) { Button("Move to the Trash", role: .destructive) { p.close(); nav.go(.init(place: .game, game: s.gameId)); m.delete(s) } }
  }

  var video: some View {
    ZStack {
      if Demo.on { Shot(s: s) } else { Color.black; PlayerView(player: p.player) }
      if !p.on { Circle().fill(.black.opacity(0.55)).frame(width: 78, height: 78).overlay(Image(systemName: "play.fill").font(.system(size: 30)).foregroundStyle(ink).offset(x: 3)).transition(.scale(scale: 0.8).combined(with: .opacity)) }
    }
    .aspectRatio(16 / 9, contentMode: .fit).clipShape(RoundedRectangle(cornerRadius: 14)).overlay(RoundedRectangle(cornerRadius: 14).strokeBorder(.white.opacity(0.08)))
    .shadow(color: .black.opacity(0.45), radius: 22, y: 10).contentShape(Rectangle()).onTapGesture { p.toggle() }.animation(.easeOut(duration: 0.15), value: p.on)
  }

  var controls: some View {
    HStack(spacing: 10) {
      Button { p.seek(p.now - 10) } label: { Image(systemName: "gobackward.10") }.buttonStyle(.pill)
      Button { p.toggle() } label: { Image(systemName: p.on ? "pause.fill" : "play.fill").frame(width: 20) }.buttonStyle(.mainPill).keyboardShortcut(.space, modifiers: [])
      Button { p.seek(min(total, p.now + 10)) } label: { Image(systemName: "goforward.10") }.buttonStyle(.pill)
      Text("\(Text(length(Int(p.now * 1000))).bold()) / \(length(s.durationMs))").font(.system(size: 14).monospacedDigit()).foregroundStyle(ink).padding(.leading, 6)
      Spacer()
      if nav.clipping {
        Button("[  Set in") { a = min(p.now, total - 1); if b < a + 1 { b = min(total, a + 30) } }.buttonStyle(.pill).keyboardShortcut("i", modifiers: [])
        Button("Set out  ]") { b = max(p.now, 1); if a > b - 1 { a = max(0, b - 30) } }.buttonStyle(.pill).keyboardShortcut("o", modifiers: [])
      } else {
        SoundPick(names: s.trackNames, track: $track).onChange(of: track) { p.hear($0) }
        Button { withAnimation(.easeInOut(duration: 0.25)) { big.toggle() } } label: { Image(systemName: big ? "arrow.down.right.and.arrow.up.left" : "arrow.up.left.and.arrow.down.right") }.buttonStyle(.pill)
        Button { a = max(0, p.now - 15); b = min(total, a + 30); withAnimation(.easeInOut(duration: 0.25)) { nav.clipping = true } } label: { Text("\(Image(systemName: "scissors"))  Make a clip") }.buttonStyle(.mainPill)
      }
    }
  }
  var save: some View {
    HStack(spacing: 10) {
      Text("Clip \(Text(length(Int(a * 1000))).bold()) to \(Text(length(Int(b * 1000))).bold()), \(length(Int((b - a) * 1000))) long").foregroundStyle(muted)
      Spacer()
      Button("Preview clip") { p.seek(a); p.until = b; p.player.play() }.buttonStyle(.pill)
      Button("Save clip") { Task { await m.clip(s, from: Int(a * 1000), to: Int(b * 1000), volumes: volumes) } }.buttonStyle(.mainPill)
    }
  }

  var side: some View {
    VStack(alignment: .leading, spacing: 14) {
      Card {
        VStack(spacing: 8) {
          fact("Length", length(s.durationMs))
          fact("Size on disk", s.video.flatMap { try? FileManager.default.attributesOfItem(atPath: $0.path)[.size] as? Int64 }.map { ByteCountFormatter.string(fromByteCount: $0, countStyle: .file) } ?? "\u{2013}")
          fact("Video", video(of: s))
          fact("Recorded by", s.raw["app_build"] as? String ?? "")
        }
      }
      HStack(spacing: 8) {
        Button("Show in Finder") { if let v = s.video { NSWorkspace.shared.activateFileViewerSelecting([v]) } }.buttonStyle(.pill)
        Button("Delete") { sure = true }.buttonStyle(.dangerPill)
      }
      Text("Moments (\(s.markers.count))").font(.system(size: 15, weight: .semibold))
      if s.markers.isEmpty { Text("Press Control + Option + M in a game to mark one.").font(.system(size: 13)).foregroundStyle(muted) }
      ScrollView {
        VStack(spacing: 8) {
          ForEach(s.markers) { k in
            HStack(spacing: 10) {
              Shot(s: s, at: k.timeMs).frame(width: 72, height: 41).clipShape(RoundedRectangle(cornerRadius: 6))
              VStack(alignment: .leading, spacing: 1) { Text(k.label).font(.system(size: 13.5, weight: .semibold)); Text(length(k.timeMs)).font(.system(size: 12)).foregroundStyle(muted) }
              Spacer()
              Button("Clip") { a = max(0, Double(k.timeMs) / 1000 - 20); b = min(total, a + 30); p.seek(a); withAnimation { nav.clipping = true } }.buttonStyle(.pill)
            }.padding(8).background(panel.opacity(0.80), in: RoundedRectangle(cornerRadius: 10)).contentShape(Rectangle()).onTapGesture { p.seek(Double(k.timeMs) / 1000 - 5); p.player.play() }
          }
        }
      }
    }
  }
  func fact(_ k: String, _ v: String) -> some View { HStack { Text(k).foregroundStyle(muted); Spacer(); Text(v) }.font(.system(size: 13)) }
  func video(of s: Session) -> String {
    let f = (s.raw["files"] as? [Json])?.first, w = f?["width"] as? Int ?? 0, h = f?["height"] as? Int ?? 0
    return "\(w)\u{00D7}\(h) \u{00B7} \((s.raw["encoder"] as? String ?? "").hasPrefix("hevc") ? "H.265" : "H.264")"
  }
}

/// How loud each sound is in the clip. You hear every change while it plays, and it's saved the way it sounds.
struct MixerPanel: View {
  let names: [String], faders: [Int], volumes: [Int: Float]
  @Binding var loud: [Int: Float]
  @Binding var off: Set<Int>
  var body: some View {
    Card {
      VStack(alignment: .leading, spacing: 12) {
        Text("Sound").font(.system(size: 16, weight: .semibold))
        HStack(spacing: 8) {
          ForEach(faders, id: \.self) { n in
            VStack(spacing: 10) {
              Text(n < names.count ? names[n] : "?").font(.system(size: 12.5, weight: .semibold)).multilineTextAlignment(.center).lineLimit(2, reservesSpace: true).foregroundStyle(off.contains(n) ? muted : ink)
              Fader(value: Binding(get: { loud[n] ?? volumes[n] ?? 1 }, set: { loud[n] = $0; off.remove(n) }), off: off.contains(n)).frame(height: 190)
              Text("\(Int(((volumes[n] ?? 0) * 100).rounded()))%").font(.system(size: 12.5, weight: .semibold).monospacedDigit())
              Button { Look.shared.ambience.play("tap"); if off.contains(n) { off.remove(n) } else { off.insert(n) } } label: { Image(systemName: off.contains(n) || volumes[n] == 0 ? "speaker.slash.fill" : "speaker.wave.2.fill").frame(width: 34, height: 24).contentShape(Rectangle()) }.buttonStyle(.plain)
            }.padding(.vertical, 12).frame(maxWidth: .infinity).background(panel2.opacity(0.7), in: RoundedRectangle(cornerRadius: 11))
          }
        }
        Text("You hear every change while it plays. The clip is saved the way it sounds.").font(.system(size: 12.5)).foregroundStyle(muted).fixedSize(horizontal: false, vertical: true)
        if loud.count + off.count > 0 { Button("Put it back") { loud = [:]; off = [] }.buttonStyle(Link()) }
      }
    }
  }
}
struct Fader: View {
  @Binding var value: Float
  let off: Bool
  var body: some View {
    GeometryReader { g in
      let h: CGFloat = g.size.height - 22
      let y: CGFloat = CGFloat(1 - value) * h
      ZStack(alignment: .top) {
        Capsule().fill(.black.opacity(0.75)).frame(width: 7).frame(maxHeight: .infinity)
        Capsule().fill(off ? AnyShapeStyle(muted.opacity(0.4)) : AnyShapeStyle(LinearGradient(colors: [accent2, accent], startPoint: .top, endPoint: .bottom))).frame(width: 7, height: max(0, g.size.height - y - 11)).offset(y: y + 11)
        RoundedRectangle(cornerRadius: 6).fill(LinearGradient(colors: [.white, Color(hex: "#cfccdd")], startPoint: .top, endPoint: .bottom)).frame(width: 36, height: 22).overlay(Rectangle().fill(.black.opacity(0.6)).frame(width: 20, height: 1.5)).shadow(color: .black.opacity(0.5), radius: 3, y: 2).offset(y: y)
      }.frame(maxWidth: .infinity).contentShape(Rectangle())
        .gesture(DragGesture(minimumDistance: 0).onChanged { value = Float(min(max(1 - ($0.location.y - 11) / h, 0), 1)) })
        .onTapGesture(count: 2) { value = 1 }
    }
  }
}

struct SoundPick: View {
  let names: [String]
  @Binding var track: Int
  @State var open = false
  var body: some View {
    Button { open = true } label: { Text("\(Image(systemName: "music.note"))  \(track < names.count ? names[track] : "Sound")") }.buttonStyle(.pill)
      .popover(isPresented: $open, arrowEdge: .top) {
        VStack(alignment: .leading, spacing: 8) {
          ForEach(Array(names.enumerated()), id: \.offset) { i, n in
            Button { track = i; open = false } label: { HStack { Image(systemName: i == track ? "checkmark" : "").frame(width: 16); Text(n); Spacer() }.frame(width: 160).contentShape(Rectangle()) }.buttonStyle(.plain)
          }
        }.padding(14)
      }
  }
}

/// The whole match, with its marked moments.
struct Timeline: View {
  let s: Session
  let now: Double, total: Double
  let clip: (Double, Double)?
  let seek: (Double) -> Void
  var body: some View {
    GeometryReader { g in
      let w: CGFloat = g.size.width
      let x: (Double) -> CGFloat = { t in CGFloat(min(max(t / total, 0), 1)) * w }
      ZStack(alignment: .leading) {
        Capsule().fill(.white.opacity(0.13)).frame(height: 7)
        if let c = clip { RoundedRectangle(cornerRadius: 4).fill(accent.opacity(0.35)).frame(width: max(4, x(c.1) - x(c.0)), height: 18).offset(x: x(c.0)) }
        Capsule().fill(bright).frame(width: max(7, x(now)), height: 7)
        ForEach(s.markers) { k in
          VStack(spacing: 0) { Circle().fill(accent2).frame(width: 9, height: 9); Rectangle().fill(accent2).frame(width: 1.5, height: 8) }.offset(x: x(Double(k.timeMs) / 1000) - 4.5, y: -11)
        }
        Circle().fill(.white).frame(width: 15, height: 15).shadow(radius: 3).offset(x: x(now) - 7.5)
      }.frame(maxHeight: .infinity).contentShape(Rectangle())
        .gesture(DragGesture(minimumDistance: 0).onChanged { seek(Double($0.location.x / w) * total) })
    }.frame(height: 34)
  }
}

/// The clip from close by, with a handle at each end.
struct ClipStrip: View {
  let s: Session
  let now: Double, total: Double
  @Binding var a: Double
  @Binding var b: Double
  let seek: (Double) -> Void
  @State var view: (Double, Double)?

  /// Where things are, for the stretch of the match that's shown.
  struct Scale {
    let from: Double, to: Double, w: CGFloat
    var span: Double { max(1, to - from) }
    func x(_ t: Double) -> CGFloat { CGFloat((t - from) / span) * w }
    func time(_ p: CGFloat) -> Double { from + Double(p / w) * span }
  }
  var body: some View {
    GeometryReader { g in strip(scale(g.size.width)).coordinateSpace(name: "strip") }.frame(height: 86)
  }
  func scale(_ w: CGFloat) -> Scale { let v = view ?? window(); return Scale(from: v.0, to: v.1, w: w) }

  func strip(_ k: Scale) -> some View {
    let left: CGFloat = k.x(a), right: CGFloat = k.x(b)
    return ZStack(alignment: .topLeading) {
      pictures(k)
      Rectangle().fill(night.opacity(0.72)).frame(width: max(0, left), height: 62)
      Rectangle().fill(night.opacity(0.72)).frame(width: max(0, k.w - right), height: 62).offset(x: right)
      RoundedRectangle(cornerRadius: 8).strokeBorder(accent, lineWidth: 3).frame(width: max(20, right - left), height: 62).offset(x: left)
      if now >= k.from && now <= k.to { needle.offset(x: k.x(now) - 1, y: -6) }
      handle.offset(x: left - 7).gesture(drag(k) { a = min(max(k.from, $0), b - 1); seek(a) })
      handle.offset(x: right - 7).gesture(drag(k) { b = max(min(k.to, $0), a + 1); seek(b) })
      times(k).offset(y: 68)
    }
  }
  func drag(_ k: Scale, _ move: @escaping (Double) -> Void) -> some Gesture {
    DragGesture(coordinateSpace: .named("strip")).onChanged { hold((k.from, k.to)); move(k.time($0.location.x)) }.onEnded { _ in view = nil }
  }
  func pictures(_ k: Scale) -> some View {
    HStack(spacing: 0) {
      ForEach(0..<14, id: \.self) { (i: Int) in Shot(s: s, at: moment(k, i)).frame(width: k.w / 14) }
    }.frame(height: 62).clipShape(RoundedRectangle(cornerRadius: 9)).opacity(0.95)
  }
  func moment(_ k: Scale, _ i: Int) -> Int { let part = (Double(i) + 0.5) / 14; return Int((k.from + k.span * part) * 1000) }
  func times(_ k: Scale) -> some View {
    HStack { Text(length(Int(k.from * 1000))); Spacer(); Text(length(Int((k.from + k.to) * 500))); Spacer(); Text(length(Int(k.to * 1000))) }
      .font(.system(size: 11.5).monospacedDigit()).foregroundStyle(muted)
  }
  var needle: some View { Rectangle().fill(.white).frame(width: 2, height: 74).overlay(alignment: .top) { Circle().fill(.white).frame(width: 10, height: 10).offset(y: -5) } }
  var handle: some View { RoundedRectangle(cornerRadius: 4).fill(accent).frame(width: 14, height: 62).overlay(Capsule().fill(night).frame(width: 2.5, height: 22)).contentShape(Rectangle()) }
  func hold(_ v: (Double, Double)) { if view == nil { view = v } }  // it doesn't move away under your hand
  func window() -> (Double, Double) { let room = min(max((b - a) / 4, 4), 60); return (max(0, a - room), min(total, b + room)) }
}

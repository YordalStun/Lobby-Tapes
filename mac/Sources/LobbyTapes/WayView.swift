import AVFoundation
import CoreImage
import Metal
import QuartzCore
import SwiftUI

/// The way from one page to another. A theme's film has the empty forest on top and two masks below it: where the page you
/// leave still shows, and where the new one does. The real pages are drawn into those.
@MainActor
final class WayPlayer: NSObject {
  let view = NSView()
  private let metal = CAMetalLayer()
  private let device = MTLCreateSystemDefaultDevice()
  private lazy var queue = device?.makeCommandQueue()
  private lazy var ci = device.map { CIContext(mtlDevice: $0) }
  private var player: AVPlayer?
  private var out: AVPlayerItemVideoOutput?
  private var timer: Timer?
  private var way = Way()
  private var leaving: CIImage?, coming: CIImage?
  private var length = 1.0, began = 0.0
  private var started: (() -> Void)?, ended: (() -> Void)?
  var stopAt: Double?  // for test pictures: it stands still there

  override init() {
    super.init()
    metal.device = device
    metal.pixelFormat = .bgra8Unorm
    metal.framebufferOnly = false
    metal.isOpaque = true
    view.layer = metal
    view.wantsLayer = true
  }

  func play(film: URL, _ w: Way, leaving a: CGImage?, coming b: CGImage?, started: @escaping () -> Void, ended: @escaping () -> Void) -> Bool {
    guard ci != nil else { return false }
    cut()
    way = w
    leaving = a.map { CIImage(cgImage: $0) }
    coming = b.map { CIImage(cgImage: $0) }
    self.started = started
    self.ended = ended
    let item = AVPlayerItem(url: film), o = AVPlayerItemVideoOutput(pixelBufferAttributes: [kCVPixelBufferPixelFormatTypeKey as String: kCVPixelFormatType_32BGRA])
    item.add(o)
    out = o
    let p = AVPlayer(playerItem: item)
    p.isMuted = true
    player = p
    length = 1.25
    began = CACurrentMediaTime()
    p.play()
    let t = Timer(timeInterval: 1 / 60, repeats: true) { [weak self] _ in MainActor.assumeIsolated { self?.tick() } }
    RunLoop.main.add(t, forMode: .common)
    timer = t
    return true
  }
  func cut() {
    timer?.invalidate()
    timer = nil
    player?.pause()
    player = nil
    out = nil
    started = nil
    let e = ended
    ended = nil
    e?()
  }

  private func tick() {
    guard let p = player, let o = out, let item = p.currentItem else { return }
    if item.status == .failed || CACurrentMediaTime() - began > 6 && stopAt == nil { return cut() }
    let d = CMTimeGetSeconds(item.duration)
    if d.isFinite && d > 0 { length = d }
    let now = o.itemTime(forHostTime: CACurrentMediaTime()), at = CMTimeGetSeconds(now) / length
    if let s = stopAt, at >= s { p.pause() }
    if o.hasNewPixelBuffer(forItemTime: now), let b = o.copyPixelBuffer(forItemTime: now, itemTimeForDisplay: nil) {
      draw(CIImage(cvPixelBuffer: b), min(max(at, 0), 1))
      if let s = started { started = nil; s() }
    }
    if at >= 1 && stopAt == nil { cut() }
  }

  private func draw(_ film: CIImage, _ t: Double) {
    let scale = view.window?.backingScaleFactor ?? 2, size = CGSize(width: view.bounds.width * scale, height: view.bounds.height * scale)
    guard size.width > 1, size.height > 1, let ci, let queue else { return }
    metal.contentsScale = scale
    metal.drawableSize = size
    let all = CGRect(origin: .zero, size: size), w = film.extent.width, h = film.extent.height, top = h * 2 / 3
    // Both fill the window the same way, so the masks stay where they belong.
    func fill(_ i: CIImage, _ from: CGRect) -> CIImage {
      let k = max(size.width / from.width, size.height / from.height)
      return i.cropped(to: from).transformed(by: CGAffineTransform(translationX: -from.minX, y: -from.minY)).transformed(by: CGAffineTransform(scaleX: k, y: k))
        .transformed(by: CGAffineTransform(translationX: (size.width - from.width * k) / 2, y: (size.height - from.height * k) / 2))
    }
    var picture = fill(film, CGRect(x: 0, y: h - top, width: w, height: top)).cropped(to: all)
    for (page, poses, x) in [(leaving, way.leaving, 0.0), (coming, way.coming, w / 2)] {
      guard let page else { continue }
      let p = Way.pose(poses, t), around = CGPoint(x: p[1] * size.width, y: (1 - p[2]) * size.height)
      let k = CGSize(width: size.width / page.extent.width, height: size.height / page.extent.height)
      let there = page.transformed(by: CGAffineTransform(scaleX: k.width, y: k.height))
        .transformed(by: CGAffineTransform(translationX: around.x + p[3] * size.width, y: around.y - p[4] * size.height).scaledBy(x: p[0], y: p[0]).translatedBy(x: -around.x, y: -around.y))
      let mask = fill(film, CGRect(x: x, y: 0, width: w / 2, height: h - top)).cropped(to: all)
      picture = there.composited(over: picture).cropped(to: all).applyingFilter("CIBlendWithMask", parameters: [kCIInputBackgroundImageKey: picture, kCIInputMaskImageKey: mask])
    }
    guard let d = metal.nextDrawable(), let c = queue.makeCommandBuffer() else { return }
    ci.render(picture, to: d.texture, commandBuffer: c, bounds: all, colorSpace: CGColorSpace(name: CGColorSpace.sRGB)!)
    c.present(d)
    c.commit()
  }
}
struct WayHost: NSViewRepresentable {
  let player: WayPlayer
  func makeNSView(context: Context) -> NSView { player.view }
  func updateNSView(_ v: NSView, context: Context) {}
}

/// Holds the page, so a picture of it can be taken when you leave.
struct PageHost<C: View>: NSViewRepresentable {
  let nav: Nav
  @ViewBuilder let content: C
  func makeNSView(context: Context) -> NSHostingView<C> {
    let v = NSHostingView(rootView: content)
    v.sizingOptions = []
    if #available(macOS 13.3, *) { v.safeAreaRegions = [] }  // else it keeps clear of the title bar, and sits lower than its picture
    nav.page = v
    return v
  }
  func updateNSView(_ v: NSHostingView<C>, context: Context) { v.rootView = content }
}

@MainActor
final class Nav: ObservableObject {
  struct Spot: Equatable { var place = Place.library; var game = ""; var match = ""; var section = "" }
  @Published private(set) var at = Spot()
  @Published private(set) var under = true      // the way hasn't covered the page yet, or is over
  @Published private(set) var travelling = false
  @Published var clipping = false
  let way = WayPlayer()
  weak var page: NSView?
  /// Makes the page for a spot, to take a picture of where you're going.
  var make: ((Spot) -> AnyView)?
  private var before: Spot?                     // what Crew and Settings go back to

  static func picture(_ v: NSView) -> CGImage? {
    guard v.bounds.width > 1, let r = v.bitmapImageRepForCachingDisplay(in: v.bounds) else { return nil }
    v.cacheDisplay(in: v.bounds, to: r)
    return r.cgImage
  }

  func toggle(_ p: Place) {
    if at.place == p { go(before ?? Spot()) } else { if at.place != .crew && at.place != .settings { before = at }; go(Spot(place: p)) }
  }
  func go(_ to: Spot) {
    guard to != at else { return }
    clipping = false
    let look = Look.shared, from = at.place
    look.ambience.go(to.place)
    if from != to.place, look.moving, look.active, let page, let make, let film = look.theme.file("\(from.rawValue)-\(to.place.rawValue).mp4") {
      let w = look.theme.file("\(from.rawValue)-\(to.place.rawValue).json").flatMap { try? Data(contentsOf: $0) }.flatMap { try? JSONDecoder().decode(Way.self, from: $0) } ?? Way()
      let a = Nav.picture(page)
      // The new page, somewhere nobody sees it.
      let host = NSHostingView(rootView: make(to)), win = NSWindow(contentRect: page.bounds, styleMask: .borderless, backing: .buffered, defer: false)
      win.isReleasedWhenClosed = false
      win.isOpaque = false
      win.backgroundColor = .clear
      win.appearance = NSAppearance(named: .darkAqua)
      host.frame = page.bounds
      win.contentView = host
      host.layoutSubtreeIfNeeded()
      let b = Nav.picture(host)
      win.close()
      if way.play(film: film, w, leaving: a, coming: b, started: { [weak self] in
        guard let self else { return }
        self.travelling = true
        self.at = to
      }, ended: { [weak self] in
        guard let self else { return }
        if self.at != to { self.at = to }
        self.travelling = false
      }) {
        look.ambience.way(look.theme.file("\(from.rawValue)-\(to.place.rawValue).m4a"))
        return
      }
    }
    withAnimation(.easeInOut(duration: 0.35)) { at = to }
  }
}

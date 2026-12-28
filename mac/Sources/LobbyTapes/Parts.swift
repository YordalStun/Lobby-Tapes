import AVFoundation
import LobbyCore
import LobbyRecorder
import SwiftUI

func length(_ ms: Int) -> String { let s = ms / 1000; return s >= 3600 ? String(format: "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60) : String(format: "%d:%02d", s / 60, s % 60) }
func played(_ ms: Int) -> String { let m = ms / 60000; return m >= 60 ? "\(m / 60)h \(m % 60)m" : m > 0 ? "\(m)m" : "\(ms / 1000)s" }
func when(_ d: Date?) -> String {
  guard let d else { return "" }
  let t = d.formatted(date: .omitted, time: .shortened)
  return Calendar.current.isDateInToday(d) ? "Today, \(t)" : Calendar.current.isDateInYesterday(d) ? "Yesterday, \(t)" : "\(d.formatted(.dateTime.day().month(.abbreviated))), \(t)"
}

struct Pill: ButtonStyle {
  var main = false
  var danger = false
  var chosen = false
  func makeBody(configuration c: Configuration) -> some View { Inside(c: c, main: main, danger: danger, chosen: chosen) }
  struct Inside: View {
    let c: ButtonStyleConfiguration
    let main: Bool, danger: Bool, chosen: Bool
    @State private var over = false
    @Environment(\.isEnabled) var on
    var body: some View {
      c.label.font(.system(size: 13, weight: .semibold)).lineLimit(1).fixedSize()
        .foregroundStyle(main ? night : danger ? Color(hex: "#ff8a8a") : ink)
        .padding(.horizontal, 15).padding(.vertical, 8)
        .background {
          Capsule().fill(main ? AnyShapeStyle(bright) : AnyShapeStyle((over ? panel2 : panel).opacity(0.86)))
          Capsule().strokeBorder(chosen ? accent : Color.white.opacity(over ? 0.24 : 0.11), lineWidth: 1)
        }
        .brightness(main && over ? 0.07 : 0).scaleEffect(c.isPressed ? 0.96 : 1).opacity(on ? 1 : 0.45)
        .animation(.easeOut(duration: 0.12), value: c.isPressed).animation(.easeOut(duration: 0.15), value: over)
        .contentShape(Capsule())
        .onHover { over = $0; if $0 && on { Look.shared.ambience.play("tick") } }
        .onChange(of: c.isPressed) { if $0 { Look.shared.ambience.play("tap") } }
    }
  }
}
extension ButtonStyle where Self == Pill {
  static var pill: Pill { Pill() }
  static var mainPill: Pill { Pill(main: true) }
  static var dangerPill: Pill { Pill(danger: true) }
}
/// A tile that comes up a little when you're on it.
struct Lift: ButtonStyle {
  func makeBody(configuration c: Configuration) -> some View { Inside(c: c) }
  struct Inside: View {
    let c: ButtonStyleConfiguration
    @State private var over = false
    var body: some View {
      c.label.overlay(RoundedRectangle(cornerRadius: 16).strokeBorder(over ? accent.opacity(0.7) : .white.opacity(0.08), lineWidth: over ? 1.5 : 1))
        .shadow(color: .black.opacity(over ? 0.5 : 0.25), radius: over ? 18 : 8, y: over ? 10 : 4)
        .offset(y: over ? -4 : 0).scaleEffect(c.isPressed ? 0.985 : 1)
        .animation(.spring(response: 0.28, dampingFraction: 0.75), value: over)
        .onHover { over = $0; if $0 { Look.shared.ambience.play("tick") } }
        .onChange(of: c.isPressed) { if $0 { Look.shared.ambience.play("tap") } }
    }
  }
}
struct Link: ButtonStyle {
  func makeBody(configuration c: Configuration) -> some View {
    c.label.font(.system(size: 13.5)).foregroundStyle(accent).opacity(c.isPressed ? 0.6 : 1).contentShape(Rectangle())
      .onChange(of: c.isPressed) { if $0 { Look.shared.ambience.play("tap") } }
  }
}
struct Switch: ToggleStyle {
  func makeBody(configuration c: Configuration) -> some View {
    HStack {
      c.label
      Spacer(minLength: 12)
      ZStack(alignment: c.isOn ? .trailing : .leading) {
        Capsule().fill(c.isOn ? AnyShapeStyle(bright) : AnyShapeStyle(Color.white.opacity(0.18))).frame(width: 42, height: 24)
        Circle().fill(.white).frame(width: 18, height: 18).padding(3).shadow(radius: 1)
      }.onTapGesture { Look.shared.ambience.play("tap"); withAnimation(.spring(response: 0.25)) { c.isOn.toggle() } }
        .accessibilityElement().accessibilityAddTraits(.isButton)
    }
  }
}

struct Card<C: View>: View {
  var edge: Color?
  @ViewBuilder var content: C
  init(edge: Color? = nil, @ViewBuilder content: () -> C) { self.edge = edge; self.content = content() }
  var body: some View {
    content.padding(16).frame(maxWidth: .infinity, alignment: .leading)
      .background(panel.opacity(0.80), in: RoundedRectangle(cornerRadius: 14))
      .overlay(RoundedRectangle(cornerRadius: 14).strokeBorder(.white.opacity(0.07)))
      .overlay(alignment: .leading) { if let edge { Capsule().fill(edge).frame(width: 3).padding(.vertical, 12) } }
  }
}
struct Field: ViewModifier {
  func body(content: Content) -> some View {
    content.textFieldStyle(.plain).font(.system(size: 14)).padding(.horizontal, 12).padding(.vertical, 10)
      .background(Look.shared.c(\.well).opacity(0.75), in: RoundedRectangle(cornerRadius: 9)).overlay(RoundedRectangle(cornerRadius: 9).strokeBorder(edge))
  }
}
extension View { func field() -> some View { modifier(Field()) } }

/// Pictures out of recordings, kept so they're there at once when a page is drawn.
@MainActor
final class Pictures: ObservableObject {
  static let shared = Pictures()
  @Published private var have: [String: CGImage] = [:]
  private var asked: Set<String> = []
  func of(_ s: Session, _ ms: Int) -> CGImage? {
    let k = "\(s.id)@\(ms)"
    if let i = have[k] { return i }
    if !asked.contains(k), let v = s.video, s.state != "recording" {
      asked.insert(k)
      Task { if let i = await Videos.thumbnail(v, atMs: ms) { have[k] = i } }
    }
    return nil
  }
}
struct Shot: View {
  @ObservedObject var pictures = Pictures.shared
  let s: Session
  var at: Int?
  var body: some View {
    GeometryReader { g in
      ZStack {
        LinearGradient(colors: [panel2, night], startPoint: .top, endPoint: .bottom)
        if let i = pictures.of(s, at ?? s.durationMs * 2 / 5) { Image(decorative: i, scale: 1).resizable().scaledToFill() }
        else if Demo.on { Demo.picture(s.id, at ?? 0) }
      }.frame(width: g.size.width, height: g.size.height).clipped()
    }
  }
}
struct Chip: View {
  let what: String, value: String
  var body: some View {
    VStack(alignment: .leading, spacing: 3) { Text(what).font(.system(size: 11.5)).foregroundStyle(muted); Text(value).font(.system(size: 16, weight: .semibold)) }
      .padding(.horizontal, 14).padding(.vertical, 9).background(night.opacity(0.62), in: RoundedRectangle(cornerRadius: 10))
  }
}

/// Made-up matches and a crew, for pictures of the app (LT_DEMO=1).
@MainActor
enum Demo {
  static let on = ProcessInfo.processInfo.environment["LT_DEMO"] != nil
  static func matches(_ root: URL) -> [Session] {
    let games = [("lol", "League of Legends", 5), ("hades", "Hades", 3), ("deeprockgalactic", "Deep Rock Galactic", 2)]
    var out: [Session] = [], h = 1.0
    for (id, name, n) in games {
      for i in 0..<n {
        let d = Date(timeIntervalSinceNow: -h * 3600)
        var s = Session.new(gameId: id, gameName: name, in: root, at: d, build: "0.2.0 mac", encoder: "h264_videotoolbox", width: 2560, height: 1440)
        s.raw["id"] = "\(id)-\(i)"
        for k in 1...(6 + i) { s.mark("Marked", atMs: k * 227_000) }
        s.finish(durationMs: (27 + i * 4) * 60_000, at: d)
        out.append(s)
        h += 7
      }
    }
    return out
  }
  static func page() -> Crew.Page {
    var p = Crew.Page()
    p.crew = "Friday squad"; p.me = "sam"; p.name = "Sam"; p.invite = "friends.example.net/K7QF-9TMB-X4/ABCDEFGHJKLMNPQRSTUV"
    p.members = [.init(id: "ana", name: "Ana \u{1F525}", state: "in_game", game: "League of Legends"), .init(id: "bo", name: "Big Bo", state: "queue", game: ""),
                 .init(id: "cy", name: "Cy", state: "in_game", game: "Hades"), .init(id: "sam", name: "Sam", state: "idle", game: ""), .init(id: "dee", name: "Dee", state: "offline", game: "")]
    let t = Clock.utc(Date(timeIntervalSinceNow: -5000))
    p.videos = [.init(id: "1", owner: "ana", ownerName: "Ana \u{1F525}", game: "League of Legends", kind: "multicam", title: "", startUtc: t, durationMs: 1_860_000, bytes: 581_000_000),
                .init(id: "2", owner: "bo", ownerName: "Big Bo", game: "Hades", kind: "clip", title: "One more run", startUtc: t, durationMs: 42_000, bytes: 96_000_000)]
    p.arrivals = [.init(id: "a", computer: "LAPTOP", check: "4821")]
    return p
  }
  static func picture(_ id: String, _ at: Int) -> some View {
    var n = UInt64(5381)
    for b in (id + "\(at / 60000)").utf8 { n = n &* 33 &+ UInt64(b) }
    func r() -> Double { n = n &* 6364136223846793005 &+ 1442695040888963407; return Double(n >> 40) / Double(1 << 24) }
    let sky = [Color(hex: "#5a2f14"), Color(hex: "#1d3a63"), Color(hex: "#3b2168"), Color(hex: "#14473f")][Int(r() * 4)], ground = [Color(hex: "#27553a"), Color(hex: "#4a3a2c"), Color(hex: "#2c4a5c")][Int(r() * 3)]
    let dots = (0..<11).map { _ in (r(), r(), 0.03 + r() * 0.09, [Color.cyan, .purple, .orange, .green, .white][Int(r() * 5)]) }
    return Canvas { c, s in
      c.fill(Path(CGRect(x: 0, y: 0, width: s.width, height: s.height * 0.55)), with: .color(sky))
      c.fill(Path(CGRect(x: 0, y: s.height * 0.55, width: s.width, height: s.height * 0.45)), with: .color(ground))
      for d in dots { c.fill(Path(ellipseIn: CGRect(x: d.0 * s.width, y: d.1 * s.height, width: d.2 * s.width, height: d.2 * s.width)), with: .color(d.3.opacity(0.5))) }
    }
  }
}

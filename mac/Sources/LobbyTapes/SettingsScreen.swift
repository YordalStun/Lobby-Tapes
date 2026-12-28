import AVFoundation
import LobbyCore
import LobbyRecorder
import SwiftUI

struct SettingsPage: View {
  @EnvironmentObject var m: Model
  @ObservedObject var look = Look.shared
  enum Part: String, CaseIterable { case look = "Look", recording = "Recording", keys = "Keys", files = "Files", about = "About" }
  @State var part = Part.look
  var body: some View {
    HStack(alignment: .top, spacing: 0) {
      VStack(alignment: .leading, spacing: 4) {
        ForEach(Part.allCases, id: \.self) { p in
          Button { part = p; look.ambience.play("tap") } label: {
            HStack(spacing: 12) { Capsule().fill(p == part ? AnyShapeStyle(bright) : AnyShapeStyle(.clear)).frame(width: 3, height: 18); Text(p.rawValue).font(.system(size: 14.5, weight: p == part ? .semibold : .regular)); Spacer() }
              .padding(.vertical, 9).padding(.leading, 6).background(p == part ? panel2.opacity(0.75) : .clear, in: RoundedRectangle(cornerRadius: 9)).contentShape(Rectangle())
          }.buttonStyle(.plain)
        }
        Spacer()
      }.padding(16).frame(width: 210).frame(maxHeight: .infinity).background(panel.opacity(0.6))
      ScrollView {
        VStack(alignment: .leading, spacing: 16) {
          Text(part.rawValue).font(.system(size: 26, weight: .bold)).padding(.bottom, 4)
          switch part {
          case .look: looks
          case .recording: recording
          case .keys: row("Mark a moment", "Also in a game, while it records.") { Text("Control + Option + M").fontWeight(.semibold) }
          case .files: row("Recordings", m.root.path) { Button("Change") { m.pickFolder() }.buttonStyle(.pill); Button("Open the folder") { NSWorkspace.shared.open(m.root) }.buttonStyle(.pill) }
          case .about:
            row("Lobby Tapes for Mac \(Model.version)", "A port with its own code. It goes with build \(Crew.build) of the Windows app.") { EmptyView() }
            row("First setup", "The walk through the forest. Nothing you've set gets lost.") { Button("See it again") { UserDefaults.standard.set(0, forKey: "setupStep"); withAnimation { m.settingUp = true } }.buttonStyle(.pill) }
          }
        }.padding(30).frame(maxWidth: 820, alignment: .leading)
      }.frame(maxWidth: .infinity, alignment: .leading)
    }
  }

  var looks: some View {
    Group {
      LazyVGrid(columns: [GridItem(.adaptive(minimum: 210), spacing: 16)], spacing: 16) {
        ForEach(look.themes) { t in
          Button { look.wear(t) } label: {
            VStack(alignment: .leading, spacing: 0) {
              ZStack {
                Color(hex: t.colours.night)
                if let p = t.picture(.library), let i = NSImage(contentsOf: p) { Color.clear.overlay(Image(nsImage: i).resizable().scaledToFill()).clipped() }
              }.frame(height: 124)
              VStack(alignment: .leading, spacing: 3) {
                HStack { Text(t.name).font(.system(size: 15, weight: .semibold)); Spacer(); if t.id == look.theme.id { Image(systemName: "checkmark.circle.fill").foregroundStyle(accent) } }
                Text(t.line).font(.system(size: 12.5)).foregroundStyle(muted).lineLimit(2, reservesSpace: true).multilineTextAlignment(.leading)
              }.padding(12)
            }.background(panel.opacity(0.86)).clipShape(RoundedRectangle(cornerRadius: 16)).overlay(RoundedRectangle(cornerRadius: 16).strokeBorder(t.id == look.theme.id ? accent : .clear, lineWidth: 2)).contentShape(Rectangle())
          }.buttonStyle(Lift())
        }
      }
      row("Moving pictures", "The theme moves while you use this window. During a game it always stands still.") { Toggle("", isOn: $look.moving).toggleStyle(Switch()).frame(width: 60) }
      row("Sounds", "Every page of a theme has its own quiet sound, and buttons give a soft tap. Never during a game or a video.") { Toggle("", isOn: $look.sounds).toggleStyle(Switch()).frame(width: 60) }
      row("Volume", "Only of these sounds. Your recordings play as loud as always.") { Slider(value: $look.volume, in: 0...100).frame(width: 180); Text("\(Int(look.volume))%").monospacedDigit().frame(width: 44, alignment: .trailing) }
    }
  }
  var recording: some View {
    Group {
      row("Record games by itself", "Starts when a game is in front, and stops when it closes.") { Toggle("", isOn: $m.auto).toggleStyle(Switch()).frame(width: 60) }
      row("Record my microphone", "On a track of its own, and in the full mix.") { Toggle("", isOn: $m.mic).toggleStyle(Switch()).frame(width: 60) }
      row("Frames a second", "") { choices([30, 60, 120], $m.fps) { "\($0)" } }
      row("Size", "Larger games are made smaller, down to this.") { choices([720, 1080, 1440, 2160], $m.maxHeight) { $0 == 2160 ? "4K" : "\($0)p" } }
      row("Quality", "In Mbit/s. Auto goes by the size.") { choices([0, 4, 6, 10, 16, 24, 40], $m.mbps) { $0 == 0 ? "Auto" : "\($0)" } }
      row("H.265", "Smaller files, but not every PC plays them.") { Toggle("", isOn: $m.hevc).toggleStyle(Switch()).frame(width: 60) }
    }
  }
  func choices(_ all: [Int], _ now: Binding<Int>, _ name: @escaping (Int) -> String) -> some View {
    HStack(spacing: 6) { ForEach(all, id: \.self) { v in Button(name(v)) { now.wrappedValue = v }.buttonStyle(Pill(main: now.wrappedValue == v)) } }
  }
  func row<C: View>(_ t: String, _ hint: String, @ViewBuilder _ c: () -> C) -> some View {
    Card {
      HStack(spacing: 14) {
        VStack(alignment: .leading, spacing: 3) { Text(t).font(.system(size: 15, weight: .medium)); if !hint.isEmpty { Text(hint).font(.system(size: 12.5)).foregroundStyle(muted).fixedSize(horizontal: false, vertical: true) } }
        Spacer(minLength: 20)
        c()
      }
    }
  }
}

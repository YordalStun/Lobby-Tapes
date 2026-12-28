import CryptoKit
import Foundation

public struct Say: Error, LocalizedError, Equatable {  // a sentence for the person at the Mac
  public let text: String
  public let why: String
  public init(_ text: String, why: String = "") { self.text = text; self.why = why }
  public var errorDescription: String? { text }
}

/// The one line that lets someone into a crew. Same rules as common/src/invite.cpp.
public struct Invite: Equatable {
  public var host: String
  public var port = 8443
  public var code: String
  public var tag: String

  public var address: String {
    let h = host.contains(":") ? "[\(host)]" : host
    return port == 8443 ? h : "\(h):\(port)"
  }
  public var url: String { "https://" + (host.contains(":") ? "[\(host)]" : host) + ":\(port)" }
  public var line: String { "\(address)/\(code)/\(tag)" }

  static let codeLetters = Set("ABCDEFGHJKLMNPQRSTUVWXYZ23456789")
  static let base32 = Array("ABCDEFGHIJKLMNOPQRSTUVWXYZ234567")

  public init(host: String, port: Int = 8443, code: String, tag: String) {
    self.host = host; self.port = port; self.code = code; self.tag = tag
  }

  /// Finds the invite in whatever was pasted: a whole chat message is fine.
  public init(pasted text: String) throws {
    let words = text.split { $0.isWhitespace || "\"<>`".contains($0) }.map(String.init)
    if words.isEmpty { throw Say("Paste the line your friend sent you.") }
    var half = false
    for word in words {
      var s = Invite.withoutScheme(word)
      while let c = s.last, ".,/)".contains(c) { s.removeLast() }
      let parts = s.split(separator: "/", maxSplits: 2, omittingEmptySubsequences: false).map(String.init)
      guard parts.count >= 2, let at = Invite.parseAddress(parts[0]), let code = Invite.tidyCode(parts[1]) else { continue }
      guard parts.count == 3, let tag = Invite.tidyTag(parts[2]) else { half = true; continue }
      self.init(host: at.host, port: at.port, code: code, tag: tag)
      return
    }
    if half { throw Say("The end of that line is missing. Copy the whole line your friend sent you.") }
    throw Say("That doesn't look like an invite. It's one line, like friends.example.net/K7QF-9TMB-X4/ABCD\u{2026}")
  }

  static func withoutScheme(_ t: String) -> String {
    let s = t.trimmingCharacters(in: .whitespacesAndNewlines)
    for pre in ["https://", "http://", "gamelayers://"] where s.lowercased().hasPrefix(pre) { return String(s.dropFirst(pre.count)) }
    return s
  }

  public static func tidyCode(_ t: String) -> String? {
    let c = t.uppercased().filter { $0 != "-" && $0 != " " }
    guard c.count == 10, c.allSatisfy(codeLetters.contains) else { return nil }
    let a = Array(c)
    return String(a[0..<4]) + "-" + String(a[4..<8]) + "-" + String(a[8..<10])
  }

  static func tidyTag(_ t: String) -> String? {
    let c = t.uppercased().filter { $0 != "-" && $0 != " " }
    return c.count == 20 && c.allSatisfy(base32.contains) ? c : nil
  }

  public static func parseAddress(_ text: String) -> (host: String, port: Int)? {
    let s = String(withoutScheme(text).prefix { $0 != "/" })
    var host = s, port: String?
    if s.hasPrefix("[") {
      guard let close = s.firstIndex(of: "]") else { return nil }
      host = String(s[s.index(after: s.startIndex)..<close])
      let rest = s[s.index(after: close)...]
      if !rest.isEmpty {
        guard rest.first == ":" else { return nil }
        port = String(rest.dropFirst())
      }
    } else if s.filter({ $0 == ":" }).count == 1, let colon = s.firstIndex(of: ":") {
      host = String(s[..<colon])
      port = String(s[s.index(after: colon)...])
    }
    var n = 8443
    if let port {
      guard !port.isEmpty, port.count <= 5, port.allSatisfy({ "0123456789".contains($0) }), let p = Int(port), (1...65535).contains(p) else { return nil }
      n = p
    }
    return validHost(host) ? (host, n) : nil
  }

  static func validHost(_ h: String) -> Bool {
    func plain(_ c: Character) -> Bool { c.isASCII && (c.isLetter || c.isNumber) }
    guard let a = h.first, let z = h.last, h.count <= 253 else { return false }
    if h.contains(":") { return h.allSatisfy { $0.isHexDigit || ":.%".contains($0) } }
    return plain(a) && plain(z) && h.allSatisfy { plain($0) || "-._".contains($0) }
  }

  /// The fingerprint part: the first 100 bits of the certificate authority's SHA-256.
  public static func authorityTag(der: Data) -> String { tag(bytes: Array(SHA256.hash(data: der))) }
  static func tag(bytes: [UInt8]) -> String {
    var out = "", buf = 0, bits = 0
    for b in bytes {
      buf = ((buf << 8) | Int(b)) & 0xffff
      bits += 8
      while bits >= 5 && out.count < 20 {
        out.append(base32[(buf >> (bits - 5)) & 31])
        bits -= 5
      }
      if out.count == 20 { break }
    }
    return out
  }

  public static func validUsername(_ u: String) -> Bool {
    (2...32).contains(u.count) && u.allSatisfy { $0.isASCII && ($0.isLetter || $0.isNumber || "_-.".contains($0)) }
  }
}

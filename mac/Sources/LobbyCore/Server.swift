import Foundation
import Security

/// Where the password and this Mac's certificate are kept.
public protocol Secrets: AnyObject {
  func load() -> Data?
  func save(_ d: Data?) throws
}

public final class KeychainSecrets: Secrets {
  let name: String
  public init(_ name: String = "Lobby Tapes crew") { self.name = name }
  var query: [CFString: Any] { [kSecClass: kSecClassGenericPassword, kSecAttrService: name, kSecAttrAccount: "crew"] }
  public func load() -> Data? {
    var q = query, out: CFTypeRef?
    q[kSecReturnData] = true
    return SecItemCopyMatching(q as CFDictionary, &out) == errSecSuccess ? out as? Data : nil
  }
  public func save(_ d: Data?) throws {
    SecItemDelete(query as CFDictionary)
    guard let d else { return }
    var q = query
    q[kSecValueData] = d
    let r = SecItemAdd(q as CFDictionary, nil)
    if r != errSecSuccess { throw Say("Couldn't keep the sign-in in your keychain (\(r)).") }
  }
}

public final class MemorySecrets: Secrets {  // for the tests
  var data: Data?
  public init() {}
  public func load() -> Data? { data }
  public func save(_ d: Data?) throws { data = d }
}

func pemToDer(_ pem: String) -> Data? {
  let body = pem.components(separatedBy: "-----BEGIN CERTIFICATE-----").dropFirst().first?.components(separatedBy: "-----END").first
  return body.flatMap { Data(base64Encoded: $0, options: .ignoreUnknownCharacters) }
}

/// Speaks HTTPS with the crew's server. The server has a certificate authority of its own: only what that one signed is trusted.
final class Wire: NSObject, URLSessionDataDelegate {
  private let ca: SecCertificate?
  private let identity: SecIdentity?
  private(set) var shown: SecCertificate?  // what the server showed, when there's no authority to check it with yet
  private lazy var session: URLSession = {
    let c = URLSessionConfiguration.ephemeral
    c.requestCachePolicy = .reloadIgnoringLocalCacheData
    c.timeoutIntervalForResource = 24 * 3600
    c.waitsForConnectivity = false
    return URLSession(configuration: c, delegate: self, delegateQueue: nil)
  }()

  init(ca: SecCertificate?, identity: SecIdentity?) { self.ca = ca; self.identity = identity }
  func close() { session.finishTasksAndInvalidate() }

  static func signed(_ trust: SecTrust, by ca: SecCertificate) -> Bool {
    SecTrustSetPolicies(trust, SecPolicyCreateBasicX509())
    SecTrustSetAnchorCertificates(trust, [ca] as CFArray)
    SecTrustSetAnchorCertificatesOnly(trust, true)
    SecTrustSetNetworkFetchAllowed(trust, false)
    return SecTrustEvaluateWithError(trust, nil)
  }
  static func signed(_ cert: SecCertificate, by ca: SecCertificate) -> Bool {
    var t: SecTrust?
    return SecTrustCreateWithCertificates(cert, SecPolicyCreateBasicX509(), &t) == errSecSuccess && t.map { signed($0, by: ca) } == true
  }

  private func answer(_ c: URLAuthenticationChallenge) -> (URLSession.AuthChallengeDisposition, URLCredential?) {
    switch c.protectionSpace.authenticationMethod {
    case NSURLAuthenticationMethodServerTrust:
      guard let t = c.protectionSpace.serverTrust else { return (.cancelAuthenticationChallenge, nil) }
      if let ca { return Wire.signed(t, by: ca) ? (.useCredential, URLCredential(trust: t)) : (.cancelAuthenticationChallenge, nil) }
      shown = (SecTrustCopyCertificateChain(t) as? [SecCertificate])?.first
      return (.useCredential, URLCredential(trust: t))
    case NSURLAuthenticationMethodClientCertificate:
      guard let identity else { return (.performDefaultHandling, nil) }
      return (.useCredential, URLCredential(identity: identity, certificates: nil, persistence: .forSession))
    default: return (.performDefaultHandling, nil)
    }
  }
  func urlSession(_ s: URLSession, didReceive c: URLAuthenticationChallenge, completionHandler done: @escaping (URLSession.AuthChallengeDisposition, URLCredential?) -> Void) {
    let (d, cred) = answer(c)
    done(d, cred)
  }
  func urlSession(_ s: URLSession, task: URLSessionTask, didReceive c: URLAuthenticationChallenge, completionHandler done: @escaping (URLSession.AuthChallengeDisposition, URLCredential?) -> Void) {
    let (d, cred) = answer(c)
    done(d, cred)
  }

  func request(_ method: String, _ url: String, token: String? = nil, type: String = "application/json", timeout: TimeInterval = 15) throws -> URLRequest {
    guard let u = URL(string: url) else { throw Say("That address doesn't work.") }
    var r = URLRequest(url: u, timeoutInterval: timeout)
    r.httpMethod = method
    r.setValue(type, forHTTPHeaderField: "Content-Type")
    if let token { r.setValue("Bearer " + token, forHTTPHeaderField: "Authorization") }
    return r
  }
  func send(_ r: URLRequest, body: Data?) async throws -> (Int, Data) {
    var r = r
    r.httpBody = body ?? (r.httpMethod == "POST" ? Data() : nil)
    let (d, a) = try await session.data(for: r)
    return ((a as? HTTPURLResponse)?.statusCode ?? 0, d)
  }
  final class Watch: NSObject, URLSessionTaskDelegate {
    let told: (Double) -> Void
    var seen: NSKeyValueObservation?
    init(_ f: @escaping (Double) -> Void) { told = f }
    func urlSession(_ session: URLSession, didCreateTask task: URLSessionTask) {
      seen = task.progress.observe(\.fractionCompleted) { [told] p, _ in told(p.fractionCompleted) }
    }
  }
  func download(_ r: URLRequest, progress: @escaping (Double) -> Void) async throws -> (Int, URL) {
    let w = Watch(progress)
    let (f, a) = try await session.download(for: r, delegate: w)
    return ((a as? HTTPURLResponse)?.statusCode ?? 0, f)
  }
}

public struct Reply {
  public let status: Int
  public let json: Json
  public var ok: Bool { (200..<300).contains(status) }
  init(_ status: Int, _ d: Data) { self.status = status; json = (try? JSONSerialization.jsonObject(with: d)) as? Json ?? [:] }
  public var said: Say {
    var t = json["error"] as? String ?? "The server said \(status)"
    t = t.prefix(1).uppercased() + t.dropFirst()
    return Say(t.hasSuffix(".") ? t : t + ".", why: json["why"] as? String ?? "")
  }
}

/// This Mac's place in a crew.
public final class Crew {
  /// The Windows build this port goes with. The crew's page uses it to say who has another version.
  public static var build = 0
  private let secrets: Secrets
  private let machine: String
  private var kept: Json
  private var wire: Wire?
  private var token: String?

  public init(secrets: Secrets, machine: String) {
    self.secrets = secrets
    self.machine = machine
    kept = secrets.load().flatMap { try? JSONSerialization.jsonObject(with: $0) as? Json } ?? [:]
  }
  public var joined: Bool { kept["url"] != nil }
  public var username: String { kept["username"] as? String ?? "" }

  private func keep(_ j: Json?) throws {
    try secrets.save(j.map { try JSONSerialization.data(withJSONObject: $0) })
    kept = j ?? [:]
    wire?.close()
    wire = nil
    token = nil
  }
  public func leave() throws { try keep(nil) }

  private func open() throws -> Wire {
    if let wire { return wire }
    guard let pem = kept["ca_pem"] as? String, let der = pemToDer(pem), let ca = SecCertificateCreateWithData(nil, der as CFData),
          let p12 = Data(base64Encoded: kept["p12_base64"] as? String ?? ""), let pw = kept["p12_password"] as? String else { throw Say("This Mac isn't in a crew yet.") }
    let w = Wire(ca: ca, identity: try Crew.identity(p12, pw))
    wire = w
    return w
  }

  static func identity(_ p12: Data, _ password: String) throws -> SecIdentity {
    var how: [CFString: Any] = [kSecImportExportPassphrase: password]
    if #available(macOS 15.0, *) { how[kSecImportToMemoryOnly] = true }
    var items: CFArray?
    let r = SecPKCS12Import(p12 as CFData, how as CFDictionary, &items)
    guard r == errSecSuccess, let one = (items as? [[CFString: Any]])?.first, let id = one[kSecImportItemIdentity] else { throw Say("This Mac's certificate can't be opened (\(r)).") }
    return id as! SecIdentity
  }

  private func signIn(_ password: String) async throws {
    let w = try open()
    let b: Json = ["username": username, "password": password, "machine_id": machine, "client_build": Crew.build]
    let (s, d) = try await w.send(w.request("POST", (kept["url"] as! String) + "/api/login"), body: JSONSerialization.data(withJSONObject: b))
    let r = Reply(s, d)
    guard s == 200, let t = r.json["token"] as? String else { throw r.said }
    token = t
  }

  @discardableResult
  public func call(_ method: String, _ path: String, _ body: Json? = nil) async throws -> Reply {
    let data = try body.map { try JSONSerialization.data(withJSONObject: $0) }
    return try await send(method, path, data, type: "application/json", timeout: 15)
  }
  private func send(_ method: String, _ path: String, _ body: Data?, type: String, timeout: TimeInterval) async throws -> Reply {
    let w = try open(), url = kept["url"] as! String, pw = kept["password"] as? String ?? ""
    if token == nil { try await signIn(pw) }
    var (s, d) = try await w.send(w.request(method, url + path, token: token, type: type, timeout: timeout), body: body)
    if s == 401 {
      try await signIn(pw)
      (s, d) = try await w.send(w.request(method, url + path, token: token, type: type, timeout: timeout), body: body)
    }
    return Reply(s, d)
  }

  public func download(_ v: Video, to file: URL, progress: @escaping (Double) -> Void) async throws {
    _ = try await call("GET", "/api/me")  // signed in, or a sentence that says why not
    let w = try open()
    let (s, f) = try await w.download(w.request("GET", (kept["url"] as! String) + "/api/uploads/\(v.id)/media?bytes=\(v.bytes)", token: token, timeout: 120), progress: progress)
    guard s == 200 else { throw Reply(s, (try? Data(contentsOf: f)) ?? Data()).said }
    try FileManager.default.createDirectory(at: file.deletingLastPathComponent(), withIntermediateDirectories: true)
    try? FileManager.default.removeItem(at: file)
    try FileManager.default.moveItem(at: f, to: file)
  }

  /// Sends a file in parts. The server says where to go on from, so a dropped line loses one part at most.
  public func upload(_ file: URL, about: Json, stop: () -> Bool = { false }, progress: (Double) -> Void = { _ in }) async throws -> String {
    let bytes = (try FileManager.default.attributesOfItem(atPath: file.path)[.size] as? Int) ?? 0
    var b = about
    b["bytes"] = bytes
    let made = try await call("POST", "/api/uploads", b)
    guard made.ok, let id = made.json["id"] as? String else { throw made.said }
    let part = min(max(made.json["chunk_bytes"] as? Int ?? 8 << 20, 1 << 20), 16 << 20)
    var at = made.json["offset"] as? Int ?? 0, drops = 0
    let h = try FileHandle(forReadingFrom: file)
    defer { try? h.close() }
    while at < bytes {
      if stop() { throw CancellationError() }
      try h.seek(toOffset: UInt64(at))
      let d = try h.read(upToCount: part) ?? Data()
      if d.isEmpty { throw Say("Couldn't read the file.") }
      do {
        let r = try await send("PUT", "/api/uploads/\(id)?offset=\(at)", d, type: "application/octet-stream", timeout: 120)
        if r.status == 409, r.json["status"] as? String == "ready" { break }
        guard r.status == 200 || r.status == 409, let next = r.json["offset"] as? Int else { throw r.said }
        if r.status == 200 { drops = 0 } else { drops += 1; if drops > 5 { throw r.said } }
        at = next
      } catch let e as URLError {
        drops += 1
        if drops > 5 { throw e }
        try await Task.sleep(nanoseconds: UInt64(drops) * 2_000_000_000)
        if let q = try? await call("GET", "/api/uploads/\(id)"), let o = q.json["offset"] as? Int { at = o }
      }
      progress(Double(at) / Double(max(1, bytes)))
    }
    return id
  }

  // ---- getting in

  public struct Info {
    public var kind = "", crew = "", name = ""
    public var members: [String] = []
    public var seatsLeft = 0
  }
  public struct Ticket { public let ticket, check, username: String }

  /// The join door: before this Mac has a certificate.
  public final class Door {
    public let invite: Invite
    private var wire: Wire?
    public init(_ i: Invite) { invite = i }

    // Is this the server the invite came from? It shows its authority, the invite has its fingerprint. Nothing of yours goes before that.
    private func knock() async throws -> Wire {
      if let wire { return wire }
      let first = Wire(ca: nil, identity: nil)
      defer { first.close() }
      let r: Reply
      do {
        let (s, d) = try await first.send(first.request("GET", invite.url + "/join/hello", timeout: 10), body: nil)
        r = Reply(s, d)
      } catch let e as URLError { throw Say("Can't reach \(invite.address): \(e.localizedDescription) Is the server on, and is the address right?") }
      guard r.status == 200, let pem = r.json["ca_pem"] as? String, let der = pemToDer(pem), let ca = SecCertificateCreateWithData(nil, der as CFData) else {
        throw Say("There's something at \(invite.address), but it isn't a Lobby Tapes server.")
      }
      guard Invite.authorityTag(der: der) == invite.tag, let shown = first.shown, Wire.signed(shown, by: ca) else {
        throw Say("The server at \(invite.address) isn't the one this invite was made for. Ask for a fresh invite.")
      }
      let w = Wire(ca: ca, identity: nil)
      wire = w
      return w
    }
    private func post(_ path: String, _ b: Json) async throws -> Reply {
      let w = try await knock()
      let (s, d) = try await w.send(w.request("POST", invite.url + path), body: JSONSerialization.data(withJSONObject: b))
      return Reply(s, d)
    }

    public func look() async throws -> Info {
      let r = try await post("/join/lookup", ["code": invite.code])
      guard r.status == 200 else { throw r.said }
      return Info(kind: r.json["kind"] as? String ?? "", crew: r.json["crew"] as? String ?? "", name: r.json["name"] as? String ?? "",
                  members: r.json["members"] as? [String] ?? [], seatsLeft: r.json["seats_left"] as? Int ?? 0)
    }
    public func join(username: String, name: String, password: String, crewName: String = "", into crew: Crew) async throws {
      let r = try await post("/join", ["code": invite.code, "username": username, "display_name": name, "password": password, "crew_name": crewName])
      guard r.status == 201 else { throw r.said }
      try await crew.comeIn(r.json, invite, password)
    }
    /// In the crew already: sign in, then a computer of yours that's in has to say yes.
    public func again(username: String, password: String, computer: String) async throws -> Ticket {
      let r = try await post("/join/again", ["code": invite.code, "username": username, "password": password, "pc": computer])
      if r.json["why"] as? String == "no_certificate" { throw Say("Your crew's server needs an update before you can sign in here.") }
      guard r.status == 202, let t = r.json["ticket"] as? String else { throw r.said }
      return Ticket(ticket: t, check: r.json["check"] as? String ?? "", username: r.json["username"] as? String ?? username)
    }
    /// True once this Mac is in. False: still waiting.
    public func answered(_ t: Ticket, password: String, into crew: Crew) async throws -> Bool {
      let r = try await post("/join/wait", ["ticket": t.ticket])
      if r.status == 200 { return false }
      guard r.status == 201 else { throw r.said }
      try await crew.comeIn(r.json, invite, password)
      return true
    }
  }

  fileprivate func comeIn(_ j: Json, _ i: Invite, _ password: String) async throws {
    guard let s = j["setup_file"] as? Json, let ca = s["ca_pem"], let p12 = s["p12_base64"], let pw = s["p12_password"], let user = j["username"] else {
      throw Say("The server's answer made no sense. Is it up to date?")
    }
    try keep(["url": i.url, "username": user, "password": password, "ca_pem": ca, "p12_base64": p12, "p12_password": pw])
    try await signIn(password)
  }

  // ---- what the crew's page shows

  public struct Member: Identifiable {
    public let id, name, state, game: String
    public init(id: String, name: String, state: String, game: String) { self.id = id; self.name = name; self.state = state; self.game = game }
  }
  public struct Video: Identifiable {
    public let id, owner, ownerName, game, kind, title, startUtc: String
    public let durationMs, bytes: Int
    public init(id: String, owner: String, ownerName: String, game: String, kind: String, title: String, startUtc: String, durationMs: Int, bytes: Int) {
      self.id = id; self.owner = owner; self.ownerName = ownerName; self.game = game; self.kind = kind; self.title = title
      self.startUtc = startUtc; self.durationMs = durationMs; self.bytes = bytes
    }
  }
  public struct Arrival: Identifiable {
    public let id, computer, check: String
    public init(id: String, computer: String, check: String) { self.id = id; self.computer = computer; self.check = check }
  }
  public struct Page {
    public var crew = "", me = "", name = "", invite = ""
    public var members: [Member] = []
    public var videos: [Video] = []
    public var arrivals: [Arrival] = []
    public init() {}
  }

  public func page() async throws -> Page {
    let me = try await call("GET", "/api/me")
    guard me.ok else { throw me.said }
    let g = try await call("GET", "/api/group")
    guard g.ok else { throw g.said }
    let v = try await call("GET", "/api/multicam")
    guard v.ok else { throw v.said }
    func s(_ j: Json, _ k: String) -> String { j[k] as? String ?? "" }
    var p = Page()
    p.me = s(me.json, "username")
    p.name = s(me.json, "name")
    p.crew = s(me.json, "group")
    p.invite = s(me.json, "invite")
    p.arrivals = (me.json["arrivals"] as? [Json] ?? []).map { Arrival(id: s($0, "id"), computer: s($0, "pc"), check: s($0, "check")) }
    p.members = (g.json["members"] as? [Json] ?? []).map { Member(id: s($0, "username"), name: s($0, "name"), state: s($0, "state"), game: s($0, "game")) }
    p.videos = (v.json["videos"] as? [Json] ?? []).map {
      Video(id: s($0, "id"), owner: s($0, "owner"), ownerName: s($0, "owner_name"), game: s($0, "game"), kind: s($0, "kind"), title: s($0, "title"),
            startUtc: s($0, "start_utc"), durationMs: $0["duration_ms"] as? Int ?? 0, bytes: $0["bytes"] as? Int ?? 0)
    }
    return p
  }
  public func answer(_ a: Arrival, yes: Bool) async throws {
    let r = try await call("POST", "/api/arrivals", ["id": a.id, "yes": yes])
    if !r.ok { throw r.said }
  }
  public func here(state: String, gameId: String = "", gameName: String = "") async throws {
    let r = try await call("POST", "/api/presence", ["state": state, "game_id": gameId, "game_name": gameName, "match_key": "", "client_build": Crew.build, "lan": false])
    if !r.ok { throw r.said }
  }
}

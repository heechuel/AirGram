import CommonCrypto
import CryptoKit
import Foundation

/// Packet types (docs/mvp4-touch-design.md section 3).
public enum PacketType: UInt8 {
  case state = 1  // Windows -> Mac: pointer position, buttons, scroll
  case ping = 2   // Windows -> Mac: liveness, once per second
  case pong = 3   // Mac -> Windows: agent nonce, chosen display, its size, display list version
  case listRequest = 4  // Windows -> Mac: send the display list (answered with a DisplayList message)
  case key = 5    // Windows -> Mac (1.4): one keyboard event plus every key held (docs/mvp6-keyboard-design.md 3)
}

/// Key packet, byte 6 (`clickCount`): what the packet carries besides the held-key bitmap.
public enum KeyFlags {
  public static let event: UInt8 = 1        // byte 5 is a key that went down or up
  public static let down: UInt8 = 2         // ... down (else up)
  public static let autorepeat: UInt8 = 4   // ... auto-repeat of a held key
  public static let releaseAll: UInt8 = 8   // everything released on Windows; the bitmap is empty
  public static let inputSource: UInt8 = 16 // switch the input source (한/영 "Mac에서 직접 전환")
}

/// One packet's fields. On the wire (protocol MTA2, docs/security-hardening-design.md 2) every
/// packet is AES-256-GCM, 80 bytes: a 20-byte clear header (authenticated as AAD), a 44-byte
/// encrypted body and a 16-byte tag. The GCM nonce is header bytes 8..19, and each direction has its
/// own key, so no nonce repeats under one key:
///
///     header: 0 "MTA2"  4 type  5 direction (1 = Windows -> Mac, 2 = Mac -> Windows)  6 reserved (2) = 0
///             8 id (u64)  16 seq (u32)
///     Windows -> Mac: id = session, seq = the receiver's packet counter.
///     Mac -> Windows (Pong): id = agent nonce, seq = the agent's own send counter (`wireSeq`).
///     body:   0 type  1 buttons  2 click count  3 flags  4 session (u64)  12 agent nonce (u64)  20 seq (u32)
///             24 x  28 y  32 scroll dx  36 scroll dy (f32)  40 display w (u16)  42 display h (u16)
///
/// State / Ping / ListRequest: body bytes 40..43 are the target CGDirectDisplayID (u32, 0 = automatic).
/// Pong: x is the display list version and y the chosen CGDirectDisplayID (u32 bit patterns), 40..43
/// the size of that display in points.
public struct TouchPacket: Equatable {
  public static let leftButton: UInt8 = 1
  public static let rightButton: UInt8 = 2
  public static let pointerValid: UInt8 = 1
  /// State / Ping from older receivers (target display 0): the MacBook built-in screen instead of
  /// the AirPlay display.
  public static let targetBuiltin: UInt8 = 2
  /// Pong: this agent understands target selection; the Pong carries the chosen display, its size
  /// and the display list version.
  public static let targetEcho: UInt8 = 4
  /// Pong (1.2): touch / pen control is paused in the menu bar app (State packets are ignored).
  /// Older receivers ignore the bit.
  public static let agentPaused: UInt8 = 8
  /// Pong (1.4): this agent injects Key packets. Older receivers ignore the bit; the receiver sends
  /// keys only to agents that set it.
  public static let keyboardCapable: UInt8 = 16

  public var type: PacketType
  public var buttons: UInt8 = 0
  public var clickCount: UInt8 = 0
  public var flags: UInt8 = 0
  public var session: UInt64 = 0
  public var agentNonce: UInt64 = 0
  public var seq: UInt32 = 0
  /// Normalized position on the mirrored screen (0...1, origin top-left).
  public var x: Float = 0
  public var y: Float = 0
  /// One-shot scroll amount as a fraction of the screen size (content follows the fingers).
  public var scrollDX: Float = 0
  public var scrollDY: Float = 0
  /// Pong only: size of the target display in points.
  public var displayW: UInt16 = 0
  public var displayH: UInt16 = 0
  /// Pong only: the agent's own send counter, the header seq (part of the GCM nonce). Windows ->
  /// Mac packets carry `seq` in the header and leave this 0.
  public var wireSeq: UInt32 = 0

  public init(type: PacketType) { self.type = type }

  /// State / Ping / ListRequest: the CGDirectDisplayID the receiver selected (0 = automatic).
  public var targetDisplay: UInt32 {
    get { UInt32(displayW) | UInt32(displayH) << 16 }
    set {
      displayW = UInt16(truncatingIfNeeded: newValue)
      displayH = UInt16(truncatingIfNeeded: newValue >> 16)
    }
  }

  /// Pong: version of the agent's display list (changes when displays come, go or change size).
  public var listVersion: UInt32 {
    get { x.bitPattern }
    set { x = Float(bitPattern: newValue) }
  }

  /// Ping (1.2): the receiver's last measured round trip in ms (bytes 28..31, 0 = none). Shown in
  /// the menu bar app; older receivers send 0.
  public var pingRTTms: Float {
    get { x }
    set { x = newValue }
  }

  /// Key: the event's macOS virtual key code (byte 5).
  public var keyCode: UInt8 {
    get { buttons }
    set { buttons = newValue }
  }

  /// Key: KeyFlags (byte 6).
  public var keyFlags: UInt8 {
    get { clickCount }
    set { clickCount = newValue }
  }

  /// Key: keys held on Windows after this packet, 16 bytes (bit j of byte i = kVK 8*i+j), carried in
  /// bytes 28..43 (the bit patterns of x, y, scrollDX, scrollDY: copied, never computed with).
  public var keyBitmap: [UInt8] {
    get {
      var b = [UInt8]()
      b.reserveCapacity(16)
      for f in [x, y, scrollDX, scrollDY] {
        let u = f.bitPattern
        for j in 0..<4 { b.append(UInt8(truncatingIfNeeded: u >> (8 * UInt32(j)))) }
      }
      return b
    }
    set {
      var u = [UInt32](repeating: 0, count: 4)
      for i in 0..<min(16, newValue.count) { u[i / 4] |= UInt32(newValue[i]) << (8 * UInt32(i % 4)) }
      x = Float(bitPattern: u[0])
      y = Float(bitPattern: u[1])
      scrollDX = Float(bitPattern: u[2])
      scrollDY = Float(bitPattern: u[3])
    }
  }

  /// Pong: the CGDirectDisplayID the touches of this receiver land on.
  public var chosenDisplay: UInt32 {
    get { y.bitPattern }
    set { y = Float(bitPattern: newValue) }
  }
}

/// The two AES-256 keys of one pairing code.
public struct TouchKey {
  public let toMac: SymmetricKey      // Windows -> Mac
  public let toWindows: SymmetricKey  // Mac -> Windows

  func key(for direction: UInt8) -> SymmetricKey { direction == TouchProtocol.dirToWindows ? toWindows : toMac }
}

public enum TouchProtocol {
  public static let headerSize = 20
  public static let bodySize = 44
  public static let tagSize = 16
  public static let packetSize = headerSize + bodySize + tagSize  // 80
  public static let defaultPort: UInt16 = 47800
  public static let dirToMac: UInt8 = 1
  public static let dirToWindows: UInt8 = 2
  public static let pbkdf2Iterations: UInt32 = 600_000
  static let magic: [UInt8] = Array("MTA2".utf8)
  /// Magic of the 1.x protocol: a receiver that still needs updating.
  public static let legacyMagic: [UInt8] = Array("MTA1".utf8)
  static let salt = "mar-touch-v2/pbkdf2"

  /// K = PBKDF2-HMAC-SHA256(normalized code, "mar-touch-v2/pbkdf2", 600000, 32 bytes), then
  /// keyFromMaster(K). A few hundred ms. nil for an empty code or a CommonCrypto failure.
  public static func deriveKey(pairingCode: String, iterations: UInt32 = pbkdf2Iterations) -> TouchKey? {
    let normalized = Pairing.normalize(pairingCode)
    guard !normalized.isEmpty, let master = pbkdf2SHA256(password: normalized, salt: salt, iterations: iterations)
    else { return nil }
    return keyFromMaster(master)
  }

  /// toMac = HMAC-SHA256(K, "mar-touch-v2 windows->mac"), toWindows = HMAC-SHA256(K, "mar-touch-v2 mac->windows").
  public static func keyFromMaster(_ master: [UInt8]) -> TouchKey {
    let k = SymmetricKey(data: master)
    let toMac = HMAC<SHA256>.authenticationCode(for: Data("mar-touch-v2 windows->mac".utf8), using: k)
    let toWindows = HMAC<SHA256>.authenticationCode(for: Data("mar-touch-v2 mac->windows".utf8), using: k)
    return TouchKey(toMac: SymmetricKey(data: Data(toMac)), toWindows: SymmetricKey(data: Data(toWindows)))
  }

  /// CommonCrypto PBKDF2-HMAC-SHA256, 32 bytes. nil on failure.
  public static func pbkdf2SHA256(password: String, salt: String, iterations: UInt32) -> [UInt8]? {
    let pw = Array(password.utf8)
    let s = Array(salt.utf8)
    var out = [UInt8](repeating: 0, count: 32)
    let status = pw.withUnsafeBufferPointer { p in
      s.withUnsafeBufferPointer { sp in
        CCKeyDerivationPBKDF(CCPBKDFAlgorithm(kCCPBKDF2),
                             UnsafeRawPointer(p.baseAddress!).assumingMemoryBound(to: Int8.self), pw.count,
                             sp.baseAddress!, s.count, CCPseudoRandomAlgorithm(kCCPRFHmacAlgSHA256), iterations,
                             &out, 32)
      }
    }
    return status == Int32(kCCSuccess) ? out : nil
  }

  static func direction(of type: PacketType) -> UInt8 { type == .pong ? dirToWindows : dirToMac }

  static func header(magic m: [UInt8], type: UInt8, direction: UInt8, id: UInt64, seq: UInt32) -> [UInt8] {
    var h = m + [type, direction, 0, 0]
    appendLE(&h, id)
    appendLE(&h, seq)
    return h
  }

  /// AES-256-GCM, nonce = header bytes 8..19, AAD = the header. Returns header || ciphertext || tag.
  static func seal(header h: [UInt8], body: [UInt8], key: SymmetricKey) -> Data? {
    guard let nonce = try? AES.GCM.Nonce(data: h[8..<20]),
          let box = try? AES.GCM.seal(body, using: key, nonce: nonce, authenticating: h)
    else { return nil }
    return Data(h) + box.ciphertext + box.tag
  }

  /// The decrypted body of header || ciphertext || tag; nil if the tag does not verify.
  static func open(_ b: [UInt8], key: SymmetricKey) -> [UInt8]? {
    guard b.count >= headerSize + tagSize, let nonce = try? AES.GCM.Nonce(data: b[8..<20]),
          let box = try? AES.GCM.SealedBox(nonce: nonce, ciphertext: b[headerSize..<(b.count - tagSize)],
                                           tag: b[(b.count - tagSize)...]),
          let plain = try? AES.GCM.open(box, using: key, authenticating: b[0..<headerSize])
    else { return nil }
    return [UInt8](plain)
  }

  /// Direction and header follow the type (Pong: Mac -> Windows with id = agent nonce and seq =
  /// `wireSeq`; everything else Windows -> Mac with id = session and seq = `seq`). nil only if
  /// CryptoKit fails: then nothing is sent.
  public static func encode(_ p: TouchPacket, key: TouchKey) -> Data? {
    let dir = direction(of: p.type)
    let h = header(magic: magic, type: p.type.rawValue, direction: dir,
                   id: dir == dirToWindows ? p.agentNonce : p.session,
                   seq: dir == dirToWindows ? p.wireSeq : p.seq)
    var b: [UInt8] = [p.type.rawValue, p.buttons, p.clickCount, p.flags]
    b.reserveCapacity(bodySize)
    appendLE(&b, p.session)
    appendLE(&b, p.agentNonce)
    appendLE(&b, p.seq)
    appendLE(&b, p.x.bitPattern)
    appendLE(&b, p.y.bitPattern)
    appendLE(&b, p.scrollDX.bitPattern)
    appendLE(&b, p.scrollDY.bitPattern)
    appendLE(&b, p.displayW)
    appendLE(&b, p.displayH)
    return seal(header: h, body: b, key: key.key(for: dir))
  }

  /// Checks size, magic, the direction of the type, the GCM tag (header as AAD) and that the body
  /// agrees with the header. nil for anything else.
  public static func decode(_ data: Data, key: TouchKey) -> TouchPacket? {
    guard data.count == packetSize else { return nil }
    let b = [UInt8](data)
    guard Array(b[0..<4]) == magic, let type = PacketType(rawValue: b[4]), b[5] == direction(of: type),
          b[6] == 0, b[7] == 0, let body = open(b, key: key.key(for: b[5])), body.count == bodySize,
          body[0] == type.rawValue
    else { return nil }
    var p = TouchPacket(type: type)
    p.buttons = body[1]
    p.clickCount = body[2]
    p.flags = body[3]
    p.session = readLE(body, 4)
    p.agentNonce = readLE(body, 12)
    p.seq = readLE(body, 20)
    p.x = Float(bitPattern: readLE(body, 24))
    p.y = Float(bitPattern: readLE(body, 28))
    p.scrollDX = Float(bitPattern: readLE(body, 32))
    p.scrollDY = Float(bitPattern: readLE(body, 36))
    p.displayW = readLE(body, 40)
    p.displayH = readLE(body, 42)
    let id: UInt64 = readLE(b, 8)
    let seq: UInt32 = readLE(b, 16)
    if b[5] == dirToWindows {
      guard p.agentNonce == id else { return nil }
      p.wireSeq = seq
    } else {
      guard p.session == id, p.seq == seq else { return nil }
    }
    return p
  }

  /// A 1.x packet ("MTA1" / "MTL1"): the receiver needs the 2.0 update. Never trusted, only noticed.
  public static func isLegacy(_ data: Data) -> Bool {
    data.count >= 4 && (Array(data.prefix(4)) == legacyMagic || Array(data.prefix(4)) == Array("MTL1".utf8))
  }

  static func appendLE<T: FixedWidthInteger>(_ b: inout [UInt8], _ v: T) {
    var le = v.littleEndian
    withUnsafeBytes(of: &le) { b.append(contentsOf: $0) }
  }

  static func readLE<T: FixedWidthInteger>(_ b: [UInt8], _ offset: Int) -> T {
    var v: T = 0
    for i in 0..<MemoryLayout<T>.size {
      v |= T(truncatingIfNeeded: b[offset + i]) << (8 * i)
    }
    return v
  }
}

/// Rejects replayed State / Key packets: per sender session, seq must grow. Remembers the most recent
/// `capacity` sessions. Forgetting one would let its old packets in again, so `accept` reports it
/// (`.acceptedOverCapacity`) and the agent then draws a new agent nonce, which every older State /
/// Key packet carries the wrong value of (audit N-3).
public struct ReplayGuard {
  public enum Verdict: Equatable { case accepted, acceptedOverCapacity, rejected }

  public let capacity: Int
  private var lastSeq: [UInt64: UInt32] = [:]
  private var order: [UInt64] = []

  public init(capacity: Int = 16) { self.capacity = capacity }

  public mutating func check(session: UInt64, seq: UInt32) -> Verdict {
    if let last = lastSeq[session] {
      guard seq > last else { return .rejected }
      lastSeq[session] = seq
      order.removeAll { $0 == session }
      order.append(session)
      return .accepted
    }
    lastSeq[session] = seq
    order.append(session)
    if order.count > capacity {
      let oldest = order.removeFirst()
      lastSeq[oldest] = nil
      return .acceptedOverCapacity
    }
    return .accepted
  }

  public mutating func accept(session: UInt64, seq: UInt32) -> Bool {
    check(session: session, seq: seq) != .rejected
  }
}

/// Only packets from this network segment are served: private, link-local and loopback addresses.
public enum AddressFilter {
  /// 4 (IPv4) or 16 (IPv6) address bytes in network order.
  public static func isLocal(bytes b: [UInt8]) -> Bool {
    if b.count == 4 { return isLocalV4(b) }
    guard b.count == 16 else { return false }
    if b[0..<10].allSatisfy({ $0 == 0 }) && b[10] == 0xff && b[11] == 0xff {  // ::ffff:a.b.c.d
      return isLocalV4(Array(b[12..<16]))
    }
    if b[0..<15].allSatisfy({ $0 == 0 }) && b[15] == 1 { return true }  // ::1
    if b[0] == 0xfe && (b[1] & 0xc0) == 0x80 { return true }  // fe80::/10 link-local
    if (b[0] & 0xfe) == 0xfc { return true }  // fc00::/7 unique local
    return false
  }

  /// Numeric address text ("192.168.0.2", "fe80::1%en0", "::1").
  public static func isLocal(_ text: String) -> Bool {
    var host = text
    if let pct = host.firstIndex(of: "%") { host = String(host[..<pct]) }
    var v4 = in_addr()
    if inet_pton(AF_INET, host, &v4) == 1 {
      return isLocal(bytes: withUnsafeBytes(of: &v4) { Array($0) })
    }
    var v6 = in6_addr()
    if inet_pton(AF_INET6, host, &v6) == 1 {
      return isLocal(bytes: withUnsafeBytes(of: &v6) { Array($0) })
    }
    return false
  }

  static func isLocalV4(_ b: [UInt8]) -> Bool {
    switch (b[0], b[1]) {
    case (10, _), (127, _): return true
    case (172, let o) where (o & 0xf0) == 16: return true
    case (192, 168), (169, 254): return true
    default: return false
    }
  }
}

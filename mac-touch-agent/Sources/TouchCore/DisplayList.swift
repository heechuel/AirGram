import CryptoKit
import Foundation

/// One active Mac display as the receiver's F1 > 입력 제어 > 터치 대상 list shows it.
public struct MacDisplay: Equatable, Codable {
  public var id: UInt32
  public var name: String
  /// Size in points (CGDisplayBounds) and pixels (current display mode).
  public var w: Int
  public var h: Int
  public var pw: Int
  public var ph: Int
  public var builtin: Bool
  public var main: Bool
  /// The display this one mirrors (CGDisplayMirrorsDisplay), 0 if it shows its own content.
  public var mirrors: UInt32

  public init(id: UInt32, name: String, w: Int, h: Int, pw: Int = 0, ph: Int = 0, builtin: Bool = false,
              main: Bool = false, mirrors: UInt32 = 0) {
    self.id = id
    self.name = name
    self.w = w
    self.h = h
    self.pw = pw
    self.ph = ph
    self.builtin = builtin
    self.main = main
    self.mirrors = mirrors
  }

  public var info: DisplayInfo {
    DisplayInfo(id: id, name: name, isBuiltin: builtin, isMain: main, mirrorsID: mirrors)
  }
}

/// The current display list and its version. The version starts at 1 and grows whenever the list
/// changes (a display connected / disconnected / resized / renamed / mirrored), so the receiver
/// sees from any Pong that it should ask for the list again.
public struct DisplayListState {
  public private(set) var version: UInt32 = 1
  public private(set) var displays: [MacDisplay] = []

  public init() {}

  /// true if the list changed (version bumped). The first list keeps version 1.
  @discardableResult
  public mutating func update(_ new: [MacDisplay]) -> Bool {
    guard new != displays else { return false }
    if !displays.isEmpty || version != 1 { version &+= 1 }
    if version == 0 { version = 1 }
    displays = new
    return true
  }
}

/// Display list message (Mac -> Windows, the answer to a ListRequest), little-endian, AES-256-GCM
/// like the packets (docs/security-hardening-design.md 2):
///
///     header: 0 "MTL2"  4 type 0  5 direction 2  6 reserved (2)  8 agent nonce (u64)  16 agent send seq (u32)
///     encrypted body: 0 session (u64, of the request)  8 list version (u32)  12 JSON length (u16)  14 JSON
///     then the 16-byte tag (key: toWindows, nonce: header bytes 8..19, AAD: the header)
///
/// JSON: {"displays":[{"builtin":true,"h":956,"id":1,"main":true,"mirrors":0,"name":"…","ph":1912,
/// "pw":2940,"w":1470}, …]} — compact, keys sorted, as the Windows side writes it (byte-identical,
/// see the golden test).
public enum DisplayListMessage {
  public static let magic: [UInt8] = Array("MTL2".utf8)
  public static let bodyHeaderSize = 14
  static let overhead = TouchProtocol.headerSize + bodyHeaderSize + TouchProtocol.tagSize
  public static let maxSize = 1400  // one UDP datagram without fragmentation

  public struct Decoded: Equatable {
    public var session: UInt64
    public var agentNonce: UInt64
    public var version: UInt32
    public var wireSeq: UInt32
    public var displays: [MacDisplay]
  }

  /// Never larger than maxSize: long names are shortened, then displays dropped from the end.
  /// `wireSeq` is the agent's send counter (shared with Pongs). nil only if CryptoKit fails.
  public static func encode(session: UInt64, agentNonce: UInt64, version: UInt32, wireSeq: UInt32,
                            displays: [MacDisplay], key: TouchKey) -> Data? {
    var list = displays
    var json = Array(jsonText(list).utf8)
    if overhead + json.count > maxSize {
      list = list.map { d in
        var s = d
        if s.name.count > 40 { s.name = String(s.name.prefix(40)) }
        return s
      }
      json = Array(jsonText(list).utf8)
    }
    while overhead + json.count > maxSize && !list.isEmpty {
      list.removeLast()
      json = Array(jsonText(list).utf8)
    }
    let h = TouchProtocol.header(magic: magic, type: 0, direction: TouchProtocol.dirToWindows, id: agentNonce,
                                 seq: wireSeq)
    var b = [UInt8]()
    TouchProtocol.appendLE(&b, session)
    TouchProtocol.appendLE(&b, version)
    TouchProtocol.appendLE(&b, UInt16(json.count))
    b += json
    return TouchProtocol.seal(header: h, body: b, key: key.toWindows)
  }

  /// Checks magic, header, length and the GCM tag. nil for anything else.
  public static func decode(_ data: Data, key: TouchKey) -> Decoded? {
    let b = [UInt8](data)
    guard b.count >= overhead, b.count <= maxSize, Array(b[0..<4]) == magic, b[4] == 0,
          b[5] == TouchProtocol.dirToWindows, b[6] == 0, b[7] == 0,
          let body = TouchProtocol.open(b, key: key.toWindows)
    else { return nil }
    let len = Int(TouchProtocol.readLE(body, 12) as UInt16)
    guard bodyHeaderSize + len == body.count else { return nil }
    struct Body: Decodable { var displays: [MacDisplay] }
    guard let parsed = try? JSONDecoder().decode(Body.self, from: Data(body[bodyHeaderSize...])) else {
      return nil
    }
    return Decoded(session: TouchProtocol.readLE(body, 0), agentNonce: TouchProtocol.readLE(b, 8),
                   version: TouchProtocol.readLE(body, 8), wireSeq: TouchProtocol.readLE(b, 16),
                   displays: parsed.displays)
  }

  /// Compact JSON with sorted keys, escaped like nlohmann::json::dump() on the Windows side.
  static func jsonText(_ displays: [MacDisplay]) -> String {
    let items = displays.map { d in
      "{\"builtin\":\(d.builtin),\"h\":\(d.h),\"id\":\(d.id),\"main\":\(d.main),\"mirrors\":\(d.mirrors),"
        + "\"name\":\(quote(d.name)),\"ph\":\(d.ph),\"pw\":\(d.pw),\"w\":\(d.w)}"
    }
    return "{\"displays\":[" + items.joined(separator: ",") + "]}"
  }

  static func quote(_ s: String) -> String {
    var out = "\""
    for u in s.unicodeScalars {
      switch u {
      case "\"": out += "\\\""
      case "\\": out += "\\\\"
      case "\u{08}": out += "\\b"
      case "\u{0C}": out += "\\f"
      case "\n": out += "\\n"
      case "\r": out += "\\r"
      case "\t": out += "\\t"
      default:
        if u.value < 0x20 {
          out += String(format: "\\u%04x", u.value)
        } else {
          out.unicodeScalars.append(u)
        }
      }
    }
    return out + "\""
  }
}

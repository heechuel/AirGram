import Foundation
import Security

/// The pairing code shared with the Windows receiver: 12 symbols from a 31-symbol alphabet
/// without look-alikes (no I, L, O, 0, 1), shown as XXXX-XXXX-XXXX (about 59 bits).
public enum Pairing {
  public static let alphabet: [Character] = Array("ABCDEFGHJKMNPQRSTUVWXYZ23456789")
  public static let length = 12

  /// Upper case without "-", spaces and tabs (same rule as the Windows side).
  public static func normalize(_ code: String) -> String {
    String(code.uppercased().filter { $0 != "-" && $0 != " " && $0 != "\t" })
  }

  /// "ABCDEFGHJKMN" -> "ABCD-EFGH-JKMN".
  public static func format(_ code: String) -> String {
    var out = ""
    for (i, c) in normalize(code).enumerated() {
      if i > 0 && i % 4 == 0 { out.append("-") }
      out.append(c)
    }
    return out
  }

  public static func isValid(_ code: String) -> Bool {
    let n = normalize(code)
    return n.count == length && n.allSatisfy { alphabet.contains($0) }
  }

  /// A new random code (SecRandomCopyBytes, rejection sampling so every symbol is equally likely).
  public static func generate() -> String {
    var symbols: [Character] = []
    while symbols.count < length {
      var byte: UInt8 = 0
      let status = SecRandomCopyBytes(kSecRandomDefault, 1, &byte)
      precondition(status == errSecSuccess, "SecRandomCopyBytes failed (\(status))")
      if byte < 248 { symbols.append(alphabet[Int(byte) % alphabet.count]) }  // 248 = 8 * 31
    }
    return format(String(symbols))
  }

  /// ~/Library/Application Support/mac-touch-agent/pairing-code
  public static var defaultURL: URL {
    FileManager.default.homeDirectoryForCurrentUser
      .appendingPathComponent("Library/Application Support/mac-touch-agent/pairing-code")
  }

  public static func load(from url: URL = defaultURL) -> String? {
    guard let text = try? String(contentsOf: url, encoding: .utf8) else { return nil }
    let code = text.trimmingCharacters(in: .whitespacesAndNewlines)
    return isValid(code) ? format(code) : nil
  }

  /// Writes the code readable by the owner only (directory 0700, file 0600, atomic rename).
  public static func save(_ code: String, to url: URL = defaultURL) throws {
    let fm = FileManager.default
    let dir = url.deletingLastPathComponent()
    try fm.createDirectory(at: dir, withIntermediateDirectories: true, attributes: [.posixPermissions: 0o700])
    let tmp = dir.appendingPathComponent(".pairing-code.tmp")
    try? fm.removeItem(at: tmp)
    guard fm.createFile(atPath: tmp.path, contents: Data((format(code) + "\n").utf8),
                        attributes: [.posixPermissions: 0o600])
    else { throw CocoaError(.fileWriteUnknown) }
    guard rename(tmp.path, url.path) == 0 else {
      throw POSIXError(POSIXErrorCode(rawValue: errno) ?? .EIO)
    }
  }

  /// The stored code, or a new one (also when `forceNew`). `created` = a new code was written.
  public static func loadOrCreate(forceNew: Bool = false, url: URL = defaultURL) throws -> (code: String, created: Bool) {
    if !forceNew, let code = load(from: url) { return (code, false) }
    let code = generate()
    try save(code, to: url)
    return (code, true)
  }
}

extension Pairing {
  /// Deletes the stored code (and the temporary file of an interrupted save). true if one existed.
  @discardableResult
  public static func forget(url: URL = defaultURL) throws -> Bool {
    let fm = FileManager.default
    try? fm.removeItem(at: url.deletingLastPathComponent().appendingPathComponent(".pairing-code.tmp"))
    guard fm.fileExists(atPath: url.path) else { return false }
    try fm.removeItem(at: url)
    return true
  }

  public static func isStored(url: URL = defaultURL) -> Bool { FileManager.default.fileExists(atPath: url.path) }
}

/// How the agent gets its pairing code (command line).
public enum PairingMode: Equatable {
  /// Default: a new code for this run only, kept in memory and never written to disk.
  case oneTime
  /// --persist: the stored code (created and stored on first use), for a fixed home setup.
  case persist
  /// --rotate-token: replace the stored code at once, then keep using it like --persist.
  case rotate
}

extension Pairing {
  /// The code for this run. `created` = new code; `stored` = it is kept on disk.
  public static func code(for mode: PairingMode, url: URL = defaultURL) throws -> (code: String, created: Bool, stored: Bool) {
    switch mode {
    case .oneTime:
      return (generate(), true, false)
    case .persist:
      let r = try loadOrCreate(url: url)
      return (r.code, r.created, true)
    case .rotate:
      let r = try loadOrCreate(forceNew: true, url: url)
      return (r.code, true, true)
    }
  }
}

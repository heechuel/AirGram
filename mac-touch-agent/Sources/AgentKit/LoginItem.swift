import Foundation

/// "로그인 시 자동 실행": a per-user LaunchAgent (~/Library/LaunchAgents/<label>.plist), which works
/// on macOS 12 (SMAppService needs 13). launchd reads the folder at every login.
///
/// Turning it on only writes the plist: it is not loaded into the running session, so it never
/// starts a second copy of the app that is already running. Turning it off deletes the plist.
/// KeepAlive restarts the app after a crash only; "종료" in the menu is a normal exit and stays quit.
public struct LoginItem {
  public let label: String
  public let executablePath: String
  public let directory: URL
  public let logPath: String

  public init(label: String, executablePath: String,
              directory: URL = FileManager.default.homeDirectoryForCurrentUser.appendingPathComponent("Library/LaunchAgents"),
              logPath: String = FileManager.default.homeDirectoryForCurrentUser
                .appendingPathComponent("Library/Logs/MacTouchAgent.log").path) {
    self.label = label
    self.executablePath = executablePath
    self.directory = directory
    self.logPath = logPath
  }

  public var plistURL: URL { directory.appendingPathComponent("\(label).plist") }

  public var plist: [String: Any] {
    [
      "Label": label,
      "ProgramArguments": [executablePath],
      "RunAtLoad": true,
      "KeepAlive": ["SuccessfulExit": false],
      "ProcessType": "Interactive",
      "LimitLoadToSessionType": "Aqua",
      "StandardOutPath": logPath,
      "StandardErrorPath": logPath,
    ]
  }

  public func plistData() throws -> Data {
    try PropertyListSerialization.data(fromPropertyList: plist, format: .xml, options: 0)
  }

  /// The program a plist on disk starts, nil if there is none (or it cannot be read).
  public func installedProgram() -> String? {
    guard let data = try? Data(contentsOf: plistURL),
          let obj = try? PropertyListSerialization.propertyList(from: data, format: nil) as? [String: Any],
          let args = obj["ProgramArguments"] as? [String]
    else { return nil }
    return args.first
  }

  public var isEnabled: Bool { FileManager.default.fileExists(atPath: plistURL.path) }

  /// The plist exists but starts another copy of the app (the app was moved): rewrite it.
  public var needsUpdate: Bool { isEnabled && installedProgram() != executablePath }

  public func enable() throws {
    let fm = FileManager.default
    try fm.createDirectory(at: directory, withIntermediateDirectories: true)
    try fm.createDirectory(at: URL(fileURLWithPath: logPath).deletingLastPathComponent(),
                           withIntermediateDirectories: true)
    try plistData().write(to: plistURL, options: .atomic)
  }

  public func disable() throws {
    guard isEnabled else { return }
    try FileManager.default.removeItem(at: plistURL)
  }
}

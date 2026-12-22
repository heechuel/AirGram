import AppKit
import CoreGraphics
import TouchCore

/// Display lookup for `--display`, `--list-displays` and the display list sent to the receiver.
public enum Displays {
  public static func active() -> [CGDirectDisplayID] {
    var count: UInt32 = 0
    guard CGGetActiveDisplayList(0, nil, &count) == .success, count > 0 else { return [] }
    var ids = [CGDirectDisplayID](repeating: 0, count: Int(count))
    guard CGGetActiveDisplayList(count, &ids, &count) == .success else { return [] }
    return Array(ids.prefix(Int(count)))
  }

  /// Localized screen name ("Built-in Retina Display", "LG HDR 4K", or the receiver name for an
  /// AirPlay display). Main thread only (NSScreen).
  public static func name(of id: CGDirectDisplayID) -> String {
    for screen in NSScreen.screens {
      let number = screen.deviceDescription[NSDeviceDescriptionKey("NSScreenNumber")] as? NSNumber
      if number?.uint32Value == id { return screen.localizedName }
    }
    return ""
  }

  /// Every active display with name, size in points and pixels, built-in / main / mirror flags.
  /// Main thread only: NSScreen is kept current by the main run loop (RunLoop.main.run() in main.swift).
  public static func snapshot() -> [MacDisplay] {
    precondition(Thread.isMainThread, "Displays.snapshot() reads NSScreen: main thread only")
    return active().map { id in
      let b = CGDisplayBounds(id)
      let mode = CGDisplayCopyDisplayMode(id)
      return MacDisplay(id: id, name: name(of: id), w: Int(b.width), h: Int(b.height), pw: mode?.pixelWidth ?? 0,
                        ph: mode?.pixelHeight ?? 0, builtin: CGDisplayIsBuiltin(id) != 0,
                        main: CGDisplayIsMain(id) != 0, mirrors: CGDisplayMirrorsDisplay(id))
    }
  }

  public static func label(_ d: MacDisplay) -> String {
    var tags: [String] = []
    if d.main { tags.append("main") }
    if d.builtin { tags.append("built-in") }
    if d.mirrors != 0 { tags.append("mirrors \(d.mirrors)") }
    if d.mirrors == 0 && CGDisplayIsInMirrorSet(d.id) != 0 { tags.append("mirror source") }
    let b = CGDisplayBounds(d.id)
    var size = "\(d.w)x\(d.h) pt, \(d.pw)x\(d.ph) px"
    if let mode = CGDisplayCopyDisplayMode(d.id), mode.refreshRate > 0 {
      size += " @ \(Int(mode.refreshRate.rounded())) Hz"
    }
    let name = d.name.isEmpty ? "-" : d.name
    return "\(d.id)\t\(name)\t\(size)\torigin (\(Int(b.minX)), \(Int(b.minY)))\t\(tags.joined(separator: ", "))"
  }

  public static func printList() {
    let list = snapshot()
    if list.isEmpty {
      print("No active displays.")
      return
    }
    print("ID\tName\tSize\tPosition\tFlags")
    for d in list { print(label(d)) }
    for mode in [TouchTargetMode.airplay, .builtin] {
      if let c = DisplaySelection.choose(mode, among: list.map(\.info)) {
        print("Automatic \"\(mode)\" -> display \(c.id) (\(c.reason))")
      }
    }
    print("""

      The receiver (Windows F1 > 입력 제어 > 터치 대상) shows these displays and picks one by ID;
      "자동 (AirPlay 화면 우선)" picks the display named like the receiver. The list follows display
      changes while the agent runs. --display main or --display <ID> fixes one display instead.
      """)
  }
}

/// The live display list. Refreshed on the main thread when macOS reports a display change
/// (CGDisplayRegisterReconfigurationCallback) and every 2 s as a safety net; read on the agent
/// queue. The version grows on every change and goes out in each Pong, so the receiver asks for
/// the new list within about a second.
public final class DisplayRegistry {
  private let queue: DispatchQueue  // the agent queue: owner of `state`
  private var state = DisplayListState()
  private var pending = false  // main thread: a refresh is already scheduled
  private var timer: Timer?

  public init(queue: DispatchQueue) { self.queue = queue }

  /// Agent queue.
  public var version: UInt32 { state.version }
  public var displays: [MacDisplay] { state.displays }

  /// Main thread, before the run loop starts: first snapshot, reconfiguration callback, timer.
  /// The command line agent lets this create NSApplication (needed for NSScreen to follow display
  /// changes) without a Dock icon or menu; the menu bar app sets its application up itself.
  public func start(setUpApplication: Bool = true) {
    precondition(Thread.isMainThread)
    if setUpApplication {
      _ = NSApplication.shared
      NSApp.setActivationPolicy(.prohibited)
    }
    let first = Displays.snapshot()
    queue.sync { _ = state.update(first) }
    let me = Unmanaged.passUnretained(self).toOpaque()  // the registry lives as long as the process
    let err = CGDisplayRegisterReconfigurationCallback({ _, flags, info in
      guard let info = info, !flags.contains(.beginConfigurationFlag) else { return }
      Unmanaged<DisplayRegistry>.fromOpaque(info).takeUnretainedValue().scheduleRefresh()
    }, me)
    if err != .success { logLine("CGDisplayRegisterReconfigurationCallback failed (\(err.rawValue)): polling only") }
    let t = Timer(timeInterval: 2, repeats: true) { [weak self] _ in self?.refresh() }
    RunLoop.main.add(t, forMode: .common)
    timer = t
  }

  /// Main thread. One callback arrives per display and change: refresh once, shortly after, when
  /// NSScreen has caught up.
  private func scheduleRefresh() {
    guard !pending else { return }
    pending = true
    DispatchQueue.main.asyncAfter(deadline: .now() + .milliseconds(300)) { [weak self] in
      self?.pending = false
      self?.refresh()
    }
  }

  /// Main thread.
  private func refresh() {
    let snap = Displays.snapshot()
    queue.async { [weak self] in
      guard let self = self, self.state.update(snap) else { return }
      let text = snap.map { d -> String in
        var s = "\(d.id) \"\(d.name)\" \(d.w)x\(d.h) pt"
        if d.builtin { s += " built-in" }
        if d.main { s += " main" }
        if d.mirrors != 0 { s += " mirrors \(d.mirrors)" }
        return s
      }
      logLine("Displays changed (list v\(self.state.version)): " + text.joined(separator: " | "))
    }
  }
}

/// Which display the normalized coordinates refer to.
/// - auto (default): follow the receiver's selection (F1 > 입력 제어 > 터치 대상), see DisplaySelection.
/// - main / <ID>: fixed display chosen on the command line, whatever the receiver selects.
public enum DisplayTarget: CustomStringConvertible {
  case auto
  case main
  case id(CGDirectDisplayID)

  public init?(_ text: String) {
    if text == "auto" {
      self = .auto
    } else if text == "main" {
      self = .main
    } else if let v = UInt32(text) {
      self = .id(v)
    } else {
      return nil
    }
  }

  /// nil for .auto (decided per packet).
  public var fixedDisplayID: CGDirectDisplayID? {
    switch self {
    case .auto: return nil
    case .main: return CGMainDisplayID()
    case .id(let v): return v
    }
  }

  public var description: String {
    switch self {
    case .auto: return "auto (follows the receiver: the display it selects, else the AirPlay display)"
    case .main: return "main (\(CGMainDisplayID()))"
    case .id(let v): return "\(v)"
    }
  }
}

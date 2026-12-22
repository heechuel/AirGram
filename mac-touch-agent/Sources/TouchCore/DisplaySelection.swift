import Foundation

/// Which Mac display the receiver's touches land on (F1 > 입력 제어 > 터치 대상 on Windows,
/// TouchPacket.targetBuiltin in State and Ping packets).
public enum TouchTargetMode: Hashable, CustomStringConvertible {
  /// The display the AirPlay receiver shows: the extended display when the Mac uses the receiver
  /// as a separate display, otherwise (same-screen mirroring) the MacBook screen.
  case airplay
  /// The MacBook built-in screen, used like a touchpad / graphics tablet.
  case builtin

  public init(flags: UInt8) {
    self = flags & TouchPacket.targetBuiltin != 0 ? .builtin : .airplay
  }

  public var description: String { self == .builtin ? "MacBook built-in screen" : "AirPlay display" }
}

/// What the agent needs to know about one active display (from CoreGraphics / NSScreen).
public struct DisplayInfo: Equatable {
  public var id: UInt32
  public var name: String
  public var isBuiltin: Bool
  public var isMain: Bool
  /// The display this one mirrors (CGDisplayMirrorsDisplay), 0 if it shows its own content.
  public var mirrorsID: UInt32

  public init(id: UInt32, name: String = "", isBuiltin: Bool = false, isMain: Bool = false, mirrorsID: UInt32 = 0) {
    self.id = id
    self.name = name
    self.isBuiltin = isBuiltin
    self.isMain = isMain
    self.mirrorsID = mirrorsID
  }
}

public struct DisplayChoice: Equatable {
  public var id: UInt32
  /// Why this display was chosen (logged when the choice changes).
  public var reason: String
}

public enum DisplaySelection {
  /// The receiver's choice: `target` (a CGDirectDisplayID from F1 > 입력 제어 > 터치 대상) when that
  /// display is active, else the display for `mode` (automatic: the AirPlay display; older receivers
  /// may ask for the built-in screen). A selected display that disappeared falls back to automatic.
  public static func choose(target: UInt32, mode: TouchTargetMode, among displays: [DisplayInfo]) -> DisplayChoice? {
    if target != 0, let d = displays.first(where: { $0.id == target }) {
      return DisplayChoice(id: d.id, reason: "selected on the receiver" + (d.name.isEmpty ? "" : " (\"\(d.name)\")"))
    }
    guard var c = choose(mode, among: displays) else { return nil }
    if target != 0 { c.reason = "selected display \(target) is not connected; automatic: " + c.reason }
    return c
  }

  /// Picks the display for `mode` among the active displays. nil only when there is none.
  ///
  /// - builtin: the built-in display; without one (lid closed with an external monitor) the main one.
  /// - airplay: a display that is not built-in and does not mirror another display, i.e. an extended
  ///   display. With several, one whose name says "AirPlay" (macOS names the AirPlay display after
  ///   the receiver, "… AirPlay" by default), then a non-main one. With none (same-screen
  ///   mirroring: the AirPlay display mirrors the MacBook screen), the built-in / main display.
  public static func choose(_ mode: TouchTargetMode, among displays: [DisplayInfo]) -> DisplayChoice? {
    guard !displays.isEmpty else { return nil }
    let fallback: DisplayChoice = {
      if let b = displays.first(where: { $0.isBuiltin }) { return DisplayChoice(id: b.id, reason: "built-in screen") }
      if let m = displays.first(where: { $0.isMain }) { return DisplayChoice(id: m.id, reason: "main display (no built-in screen)") }
      return DisplayChoice(id: displays[0].id, reason: "first display")
    }()
    switch mode {
    case .builtin:
      return fallback
    case .airplay:
      let extended = displays.filter { !$0.isBuiltin && $0.mirrorsID == 0 }
      // An external display that is the source of a mirror set (the built-in screen mirrors it)
      // shows the same picture as the MacBook: coordinates are the same either way.
      if extended.isEmpty {
        var c = fallback
        c.reason = "no extended display (same-screen mirroring): " + c.reason
        return c
      }
      if extended.count == 1 { return DisplayChoice(id: extended[0].id, reason: "extended display") }
      if let a = extended.first(where: { $0.name.range(of: "airplay", options: .caseInsensitive) != nil }) {
        return DisplayChoice(id: a.id, reason: "extended display named \"\(a.name)\"")
      }
      if let n = extended.first(where: { !$0.isMain }) {
        return DisplayChoice(id: n.id, reason: "first extended display that is not the main one (use --display <ID> to pick another)")
      }
      return DisplayChoice(id: extended[0].id, reason: "first extended display (use --display <ID> to pick another)")
    }
  }
}

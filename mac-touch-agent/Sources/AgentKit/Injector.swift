import CoreGraphics
import Foundation
import TouchCore

/// Turns State packets into mouse events (CGEvent, posted at the HID level). Runs on the agent
/// queue only.
public final class Injector {
  static let releaseAfterNs: UInt64 = 500_000_000  // no State for 500 ms while a button is held

  private let target: DisplayTarget
  private let registry: DisplayRegistry
  private let invertScroll: Bool
  private let verbose: Bool
  private let source = CGEventSource(stateID: .hidSystemState)
  private var buttons: UInt8 = 0
  private var pressClicks: Int64 = 1
  private var position: CGPoint?
  private var lastState: UInt64 = 0
  private var scrollRemainderX = 0.0
  private var scrollRemainderY = 0.0
  private var lastLogged: [String: CGDirectDisplayID] = [:]  // per receiver request: display logged

  public init(target: DisplayTarget, registry: DisplayRegistry, invertScroll: Bool, verbose: Bool) {
    self.target = target
    self.registry = registry
    self.invertScroll = invertScroll
    self.verbose = verbose
  }

  /// The display a State / Ping maps to: the CGDirectDisplayID the receiver selected if it is
  /// connected, else automatic (AirPlay display; kTargetBuiltin from older receivers: the MacBook
  /// screen). --display main / <ID> overrides everything.
  func displayID(for p: TouchPacket) -> CGDirectDisplayID {
    if let fixed = target.fixedDisplayID { return fixed }
    let mode = TouchTargetMode(flags: p.flags)
    let wanted = p.targetDisplay
    let choice = DisplaySelection.choose(target: wanted, mode: mode, among: registry.displays.map(\.info))
    let id = choice?.id ?? CGMainDisplayID()
    let request = wanted != 0 ? "display \(wanted)" : "\(mode)"
    if lastLogged[request] != id {
      if lastLogged.count > 32 { lastLogged.removeAll() }
      lastLogged[request] = id
      let b = CGDisplayBounds(id)
      logLine("Receiver target \(request) -> display \(id), \(Int(b.width))x\(Int(b.height)) pt at "
        + "(\(Int(b.minX)), \(Int(b.minY))) (\(choice?.reason ?? "main display"))")
    }
    return id
  }

  /// Size in points of a display (sent back in Pong).
  func displaySize(_ id: CGDirectDisplayID) -> (UInt16, UInt16) {
    let b = CGDisplayBounds(id)
    return (UInt16(clamping: Int(b.width)), UInt16(clamping: Int(b.height)))
  }

  func apply(_ p: TouchPacket) {
    lastState = DispatchTime.now().uptimeNanoseconds
    let b = CGDisplayBounds(displayID(for: p))
    guard b.width > 0, b.height > 0 else { return }
    var pos = position ?? currentCursor()
    if p.flags & TouchPacket.pointerValid != 0 {
      let x = CGFloat(min(max(p.x, 0), 1)), y = CGFloat(min(max(p.y, 0), 1))
      pos = CGPoint(x: min(b.minX + x * b.width, b.maxX - 1), y: min(b.minY + y * b.height, b.maxY - 1))
    }
    let wasLeft = buttons & TouchPacket.leftButton != 0, wasRight = buttons & TouchPacket.rightButton != 0
    let left = p.buttons & TouchPacket.leftButton != 0, right = p.buttons & TouchPacket.rightButton != 0

    // 1. Movement (a drag while a button is held).
    if pos != position {
      let type: CGEventType = wasLeft ? .leftMouseDragged : (wasRight ? .rightMouseDragged : .mouseMoved)
      post(type, at: pos, button: wasRight && !wasLeft ? .right : .left, clicks: wasLeft || wasRight ? pressClicks : 0)
    }
    // 2. Releases, then presses, with the click count of the press (double / triple click).
    if wasLeft && !left { post(.leftMouseUp, at: pos, button: .left, clicks: pressClicks) }
    if wasRight && !right { post(.rightMouseUp, at: pos, button: .right, clicks: pressClicks) }
    if (!wasLeft && left) || (!wasRight && right) { pressClicks = Int64(max(1, p.clickCount)) }
    if !wasLeft && left { post(.leftMouseDown, at: pos, button: .left, clicks: pressClicks) }
    if !wasRight && right { post(.rightMouseDown, at: pos, button: .right, clicks: pressClicks) }
    if verbose && p.buttons != buttons {
      logLine("buttons \(buttons) -> \(p.buttons) at (\(Int(pos.x)), \(Int(pos.y))) clicks \(pressClicks)")
    }
    buttons = p.buttons
    position = pos

    // 3. Scroll: fraction of the screen -> pixels; fractions carry over to the next packet.
    if p.scrollDX != 0 || p.scrollDY != 0 { scroll(dx: Double(p.scrollDX) * Double(b.width), dy: Double(p.scrollDY) * Double(b.height)) }
  }

  /// Called every 100 ms: lets go of buttons when the Windows side went silent (packet loss,
  /// Wi-Fi drop, receiver closed) so the Mac is never left with a stuck mouse button.
  func checkTimeout() {
    guard buttons != 0, DispatchTime.now().uptimeNanoseconds - lastState > Injector.releaseAfterNs else { return }
    logLine("No packets for 500 ms while a button was held: releasing")
    releaseAll()
  }

  public func releaseAll() {
    guard buttons != 0 else { return }
    let pos = position ?? currentCursor()
    if buttons & TouchPacket.leftButton != 0 { post(.leftMouseUp, at: pos, button: .left, clicks: pressClicks) }
    if buttons & TouchPacket.rightButton != 0 { post(.rightMouseUp, at: pos, button: .right, clicks: pressClicks) }
    buttons = 0
  }

  private func scroll(dx: Double, dy: Double) {
    let sign = invertScroll ? -1.0 : 1.0
    scrollRemainderX += dx * sign
    scrollRemainderY += dy * sign
    let wheelY = Int32(scrollRemainderY.rounded(.towardZero))
    let wheelX = Int32(scrollRemainderX.rounded(.towardZero))
    guard wheelX != 0 || wheelY != 0 else { return }
    scrollRemainderX -= Double(wheelX)
    scrollRemainderY -= Double(wheelY)
    // Positive wheel1 moves the content down, like a finger moving down on a trackpad.
    guard let e = CGEvent(scrollWheelEvent2Source: source, units: .pixel, wheelCount: 2, wheel1: wheelY,
                          wheel2: wheelX, wheel3: 0)
    else { return }
    e.setIntegerValueField(.scrollWheelEventIsContinuous, value: 1)
    e.post(tap: .cghidEventTap)
  }

  private func post(_ type: CGEventType, at pos: CGPoint, button: CGMouseButton, clicks: Int64) {
    guard let e = CGEvent(mouseEventSource: source, mouseType: type, mouseCursorPosition: pos, mouseButton: button)
    else { return }
    if clicks > 0 { e.setIntegerValueField(.mouseEventClickState, value: clicks) }
    e.post(tap: .cghidEventTap)
  }

  private func currentCursor() -> CGPoint { CGEvent(source: nil)?.location ?? .zero }
}

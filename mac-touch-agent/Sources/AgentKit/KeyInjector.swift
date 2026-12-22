import AppKit
import Carbon
import CoreGraphics
import Foundation
import TouchCore

/// Turns Key packets into keyboard events (docs/mvp6-keyboard-design.md section 4).
///
/// **Main thread only.** Creating and posting keyboard CGEvents and the Text Input Sources calls
/// (TIS*) reach HIToolbox, which asserts (and crashes) off the main thread on recent macOS. The
/// agent queue verifies packets and hands them over with `DispatchQueue.main.async`; every public
/// entry point checks the queue.
public final class KeyInjector {
  static let releaseAfterNs: UInt64 = 500_000_000  // no Key packet for 500 ms while a key is held

  private let verbose: Bool
  private let source = CGEventSource(stateID: .hidSystemState)
  private var state = TouchCore.KeyboardState()
  private var lastPacket: UInt64 = 0
  private var timer: Timer?
  private var lastKorean: String?  // 한/영 "Mac에서 직접 전환": the Korean / Latin sources used last
  private var lastLatin: String?
  private var focusWindow: NSWindow?

  /// Main thread. Starts the 100 ms watchdog on the main run loop.
  public init(verbose: Bool) {
    dispatchPrecondition(condition: .onQueue(.main))
    self.verbose = verbose
    let t = Timer(timeInterval: 0.1, repeats: true) { [weak self] _ in self?.checkTimeout() }
    RunLoop.main.add(t, forMode: .common)
    timer = t
  }

  deinit { timer?.invalidate() }

  /// Main thread: one verified Key packet.
  public func apply(_ p: TouchPacket) {
    dispatchPrecondition(condition: .onQueue(.main))
    lastPacket = DispatchTime.now().uptimeNanoseconds
    let actions = state.apply(keyCode: p.keyCode, flags: p.keyFlags, bitmap: p.keyBitmap)
    if verbose && !actions.isEmpty { logLine("keys: \(actions)") }
    perform(actions)
  }

  /// Main thread: every held key up (pause, focus lost on Windows, silence, quit).
  public func releaseAll() {
    dispatchPrecondition(condition: .onQueue(.main))
    let actions = state.releaseAll()
    if !actions.isEmpty { perform(actions) }
  }

  /// Any thread: releaseAll on the main thread (at once when called there).
  public func releaseAllOnMain() {
    if Thread.isMainThread {
      releaseAll()
    } else {
      DispatchQueue.main.async { [weak self] in self?.releaseAll() }
    }
  }

  public var anyHeld: Bool {
    dispatchPrecondition(condition: .onQueue(.main))
    return !state.held.isEmpty
  }

  private func checkTimeout() {
    guard !state.held.isEmpty, DispatchTime.now().uptimeNanoseconds - lastPacket > KeyInjector.releaseAfterNs else {
      return
    }
    logLine("No key packets for 500 ms while keys were held: releasing")
    releaseAll()
  }

  private func perform(_ actions: [TouchCore.KeyAction]) {
    for a in actions {
      switch a {
      case .down(let k, let autorepeat): post(k, down: true, autorepeat: autorepeat)
      case .up(let k): post(k, down: false, autorepeat: false)
      case .switchInputSource: switchInputSource()
      }
    }
  }

  /// `state` already reflects this event, so the flags include a modifier going down and exclude
  /// one going up, as on a real keyboard.
  private func post(_ key: UInt8, down: Bool, autorepeat: Bool) {
    guard let e = CGEvent(keyboardEventSource: source, virtualKey: CGKeyCode(key), keyDown: down) else { return }
    if TouchCore.KeyCode.isModifier(key) { e.type = .flagsChanged }
    e.flags = CGEventFlags(rawValue: state.flags)
    if autorepeat { e.setIntegerValueField(.keyboardEventAutorepeat, value: 1) }
    e.post(tap: .cghidEventTap)
  }

  // MARK: - Input source (TIS, main thread)

  private static func property<T>(_ s: TISInputSource, _ key: CFString, as _: T.Type) -> T? {
    guard let p = TISGetInputSourceProperty(s, key) else { return nil }
    return Unmanaged<AnyObject>.fromOpaque(p).takeUnretainedValue() as? T
  }

  private static func sourceID(_ s: TISInputSource) -> String? {
    property(s, kTISPropertyInputSourceID, as: String.self)
  }

  private static func currentSourceID() -> String? {
    sourceID(TISCopyCurrentKeyboardInputSource().takeRetainedValue())
  }

  /// Selectable, enabled keyboard input sources (Korean input modes such as
  /// com.apple.inputmethod.Korean.2SetKorean are kTISTypeKeyboardInputMode entries; their parent
  /// input method is not select-capable and is left out by the filter).
  private static func selectableSources() -> [(source: TISInputSource, info: TouchCore.InputSourceInfo)] {
    let filter: [String: Any] = [
      kTISPropertyInputSourceCategory as String: kTISCategoryKeyboardInputSource as String,
      kTISPropertyInputSourceIsSelectCapable as String: true,
      kTISPropertyInputSourceIsEnabled as String: true,
    ]
    guard let list = TISCreateInputSourceList(filter as CFDictionary, false)?.takeRetainedValue() as? [TISInputSource]
    else { return [] }
    return list.compactMap { s in
      guard let id = sourceID(s) else { return nil }
      let type = property(s, kTISPropertyInputSourceType, as: String.self) ?? ""
      let layout = type == (kTISTypeKeyboardLayout as String)
      let ascii = property(s, kTISPropertyInputSourceIsASCIICapable, as: Bool.self) ?? false
      let languages = property(s, kTISPropertyInputSourceLanguages, as: [String].self) ?? []
      let korean = TouchCore.InputSourceInfo.looksKorean(id: id, languages: languages, isKeyboardLayout: layout)
      return (s, TouchCore.InputSourceInfo(id: id, isKorean: korean, isLatinLayout: layout && ascii))
    }
  }

  /// 한/영 "Mac에서 직접 전환": Korean <-> the Latin layout (TouchCore.InputSourceToggle).
  private func switchInputSource() {
    let sources = KeyInjector.selectableSources()
    let currentID = KeyInjector.currentSourceID()
    if let cur = sources.first(where: { $0.info.id == currentID })?.info {
      if cur.isKorean { lastKorean = cur.id } else if cur.isLatinLayout { lastLatin = cur.id }
    }
    guard let targetID = TouchCore.InputSourceToggle.target(current: currentID, sources: sources.map({ $0.info }),
                                                            lastKorean: lastKorean, lastLatin: lastLatin),
          let target = sources.first(where: { $0.info.id == targetID })
    else {
      logLine("Input source switch: nothing to switch to (selectable: \(sources.map { $0.info.id }))")
      return
    }
    let status = TISSelectInputSource(target.source)
    guard status == 0 else {  // noErr
      logLine("Input source switch to \(targetID) failed (\(status))")
      return
    }
    if target.info.isKorean { lastKorean = targetID } else if target.info.isLatinLayout { lastLatin = targetID }
    // A known macOS issue: selecting a CJKV input method by API changes the menu bar icon, but the
    // focused text field keeps typing with the old one until focus moves. Moving key focus to a
    // tiny window of ours and back (as the open source tool macism does) makes it take effect.
    let bounced = !target.info.isLatinLayout && bounceFocus()
    DispatchQueue.main.asyncAfter(deadline: .now() + 0.25) {
      let now = KeyInjector.currentSourceID() ?? "?"
      logLine("Input source: \(currentID ?? "?") -> \(targetID)\(bounced ? " (focus bounce)" : "")"
              + (now == targetID ? "" : ", but the current source is \(now)"))
    }
  }

  /// Gives key focus to an invisible 1 pt window for 60 ms, then back to the app that had it.
  /// Needs the AppKit application (menu bar app; the command line agent creates it for displays).
  private func bounceFocus() -> Bool {
    guard let app = NSApp, app.activationPolicy() != .prohibited else { return false }
    let previous = NSWorkspace.shared.frontmostApplication
    let w: NSWindow
    if let existing = focusWindow {
      w = existing
    } else {
      w = FocusWindow(contentRect: NSRect(x: 0, y: 0, width: 1, height: 1), styleMask: .borderless,
                      backing: .buffered, defer: true)
      w.isReleasedWhenClosed = false
      w.alphaValue = 0.01
      w.ignoresMouseEvents = true
      w.level = .floating
      w.collectionBehavior = [.canJoinAllSpaces, .transient, .ignoresCycle]
      focusWindow = w
    }
    if let screen = NSScreen.main { w.setFrameOrigin(NSPoint(x: screen.frame.minX, y: screen.frame.minY)) }
    app.activate(ignoringOtherApps: true)
    w.makeKeyAndOrderFront(nil)
    DispatchQueue.main.asyncAfter(deadline: .now() + 0.06) {
      w.orderOut(nil)
      if let p = previous, p.processIdentifier != ProcessInfo.processInfo.processIdentifier {
        p.activate(options: [])
      }
    }
    return true
  }
}

/// A borderless window that can take key focus (borderless windows refuse it by default).
private final class FocusWindow: NSWindow {
  override var canBecomeKey: Bool { true }
}

/// Keyboard forwarding (1.4, docs/mvp6-keyboard-design.md section 4): which key events a Key packet
/// turns into, given the keys this Mac already holds. Pure logic (no CoreGraphics), unit tested; the
/// AgentKit KeyInjector posts the result on the main thread.

/// macOS virtual key codes (HIToolbox kVK_*) with a role here.
public enum KeyCode {
  public static let space: UInt8 = 0x31
  public static let command: UInt8 = 0x37
  public static let shift: UInt8 = 0x38
  public static let capsLock: UInt8 = 0x39
  public static let option: UInt8 = 0x3A
  public static let control: UInt8 = 0x3B
  public static let rightCommand: UInt8 = 0x36
  public static let rightShift: UInt8 = 0x3C
  public static let rightOption: UInt8 = 0x3D
  public static let rightControl: UInt8 = 0x3E
  public static let function: UInt8 = 0x3F

  /// Modifier keys are posted as flagsChanged events and set the flags of every key event.
  /// CapsLock is a lock, not a held modifier: it is posted as an ordinary key.
  public static func isModifier(_ k: UInt8) -> Bool { modifierMask(k) != 0 }

  /// CGEventFlags bits of a held modifier: the device-independent mask (maskShift 0x20000,
  /// maskControl 0x40000, maskAlternate 0x80000, maskCommand 0x100000, maskSecondaryFn 0x800000)
  /// plus the IOKit left / right device bit (NX_DEVICE*KEYMASK).
  public static func modifierMask(_ k: UInt8) -> UInt64 {
    switch k {
    case shift: return 0x20000 | 0x2
    case rightShift: return 0x20000 | 0x4
    case control: return 0x40000 | 0x1
    case rightControl: return 0x40000 | 0x2000
    case option: return 0x80000 | 0x20
    case rightOption: return 0x80000 | 0x40
    case command: return 0x100000 | 0x8
    case rightCommand: return 0x100000 | 0x10
    case function: return 0x800000
    default: return 0
    }
  }
}

/// One thing to do on this Mac.
public enum KeyAction: Equatable {
  case down(UInt8, autorepeat: Bool)
  case up(UInt8)
  /// 한/영 "Mac에서 직접 전환": select the previous (else next) keyboard input source.
  case switchInputSource
}

/// Keys this Mac holds because of the receiver. Main thread only (owned by KeyInjector).
public struct KeyboardState {
  public private(set) var held = Set<UInt8>()

  public init() {}

  /// CGEventFlags raw value for the modifiers held now (NX_NONCOALSESCEDMASK 0x100 as on real events).
  public var flags: UInt64 {
    held.reduce(UInt64(0x100)) { $0 | KeyCode.modifierMask($1) }
  }

  /// The actions for one Key packet, in order: the input source switch, the event itself, then a
  /// sync with the packet's bitmap (a lost packet is repaired by the next one): keys held here but
  /// not on Windows go up (ordinary keys before modifiers), keys held on Windows but not here go
  /// down (modifiers first).
  public mutating func apply(keyCode: UInt8, flags f: UInt8, bitmap: [UInt8]) -> [KeyAction] {
    var out: [KeyAction] = []
    if f & KeyFlags.inputSource != 0 { out.append(.switchInputSource) }
    if f & KeyFlags.event != 0 && keyCode < 128 {
      if f & KeyFlags.down != 0 {
        if held.contains(keyCode) {
          if f & KeyFlags.autorepeat != 0 { out.append(.down(keyCode, autorepeat: true)) }
        } else {
          held.insert(keyCode)
          out.append(.down(keyCode, autorepeat: false))
        }
      } else if held.remove(keyCode) != nil {
        out.append(.up(keyCode))
      }
    }
    let wanted = KeyboardState.keys(in: bitmap)
    let release = held.subtracting(wanted).sorted { KeyboardState.order($0, $1, modifiersFirst: false) }
    for k in release {
      held.remove(k)
      out.append(.up(k))
    }
    let press = wanted.subtracting(held).sorted { KeyboardState.order($0, $1, modifiersFirst: true) }
    for k in press {
      held.insert(k)
      out.append(.down(k, autorepeat: false))
    }
    return out
  }

  /// Every held key up (ordinary keys before modifiers).
  public mutating func releaseAll() -> [KeyAction] {
    let keys = held.sorted { KeyboardState.order($0, $1, modifiersFirst: false) }
    held.removeAll()
    return keys.map { .up($0) }
  }

  public static func keys(in bitmap: [UInt8]) -> Set<UInt8> {
    var s = Set<UInt8>()
    for (i, byte) in bitmap.prefix(16).enumerated() where byte != 0 {
      for j in 0..<8 where byte & (1 << j) != 0 { s.insert(UInt8(i * 8 + j)) }
    }
    return s
  }

  public static func bitmap(of keys: Set<UInt8>) -> [UInt8] {
    var b = [UInt8](repeating: 0, count: 16)
    for k in keys where k < 128 { b[Int(k) / 8] |= 1 << (k % 8) }
    return b
  }

  static func order(_ a: UInt8, _ b: UInt8, modifiersFirst: Bool) -> Bool {
    let ma = KeyCode.isModifier(a), mb = KeyCode.isModifier(b)
    if ma != mb { return modifiersFirst ? ma : mb }
    return a < b
  }
}

// MARK: - 한/영 "Mac에서 직접 전환" (1.4.1)

/// One selectable, enabled keyboard input source, as KeyInjector reads it from TIS.
public struct InputSourceInfo: Equatable {
  public let id: String
  /// A Korean input mode (com.apple.inputmethod.Korean.2SetKorean, ...) or another input method
  /// whose first language is "ko". Never a plain keyboard layout.
  public let isKorean: Bool
  /// An ASCII-capable keyboard layout (ABC, U.S., Dvorak, ...).
  public let isLatinLayout: Bool

  public init(id: String, isKorean: Bool, isLatinLayout: Bool) {
    self.id = id
    self.isKorean = isKorean
    self.isLatinLayout = isLatinLayout
  }

  /// Korean by ID (Apple's input method and its modes) or by first language.
  public static func looksKorean(id: String, languages: [String], isKeyboardLayout: Bool) -> Bool {
    if isKeyboardLayout { return false }
    return id.hasPrefix("com.apple.inputmethod.Korean") || languages.first?.hasPrefix("ko") == true
  }
}

/// Korean <-> Latin toggle, like the 한/영 key on a Korean keyboard (not "previous source", which
/// fails when the previous one was a third language or when the switch did not take).
public enum InputSourceToggle {
  /// The source to select, or nil when there is nothing else to select.
  /// - Korean now: the Latin layout used last (else the first Latin layout, else the next source).
  /// - Anything else: the Korean source used last (else the first Korean, else the next source).
  public static func target(current: String?, sources: [InputSourceInfo], lastKorean: String?,
                            lastLatin: String?) -> String? {
    let cur = sources.first { $0.id == current }
    let nowKorean = cur?.isKorean ?? (current?.hasPrefix("com.apple.inputmethod.Korean") ?? false)
    let wanted = sources.filter { nowKorean ? $0.isLatinLayout : $0.isKorean }
    let remembered = nowKorean ? lastLatin : lastKorean
    if let r = remembered, wanted.contains(where: { $0.id == r }) { return r }
    if let first = wanted.first { return first.id }
    // No Korean / Latin source: cycle like Control+Option+Space.
    guard sources.count > 1 || (sources.count == 1 && sources[0].id != current) else { return nil }
    let i = sources.firstIndex { $0.id == current } ?? -1
    return sources[(i + 1) % sources.count].id
  }
}

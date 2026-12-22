import CryptoKit
import Foundation
import XCTest

@testable import TouchCore

/// Keyboard forwarding (1.4): the Key packet shared with tests/keyboard_test.cpp, the held-key bitmap
/// and the actions KeyboardState derives from packets (docs/mvp6-keyboard-design.md 3 / 4).
final class KeyboardTests: XCTestCase {
  // Printed by keyboard_test.exe ("golden key"): Command + C held, C down, seq 43, key
  // keyFromMaster(00 01 .. 1f) (as TouchCoreTests.goldenKey()).
  let goldenKeyPacket =
    "4d5441320501000088776655443322112b0000003018ebf828fa4b1aeef9c419d5e2bfca0a29a818a99666e0d5859d7d8d0c78b9d3bd65fe7fc8e2ed6c46f58f3046e02e0d724f6e7c4d10703a031dc0"

  func goldenKey() -> TouchKey { TouchProtocol.keyFromMaster((0..<32).map { UInt8($0) }) }

  func hex<D: Sequence>(_ d: D) -> String where D.Element == UInt8 {
    d.map { String(format: "%02x", $0) }.joined()
  }

  func bytes(_ hex: String) -> Data {
    var out = Data()
    var i = hex.startIndex
    while i < hex.endIndex {
      let j = hex.index(i, offsetBy: 2)
      out.append(UInt8(hex[i..<j], radix: 16)!)
      i = j
    }
    return out
  }

  func goldenKeyFields() -> TouchPacket {
    var p = TouchPacket(type: .key)
    p.keyCode = 0x08  // kVK_ANSI_C
    p.keyFlags = KeyFlags.event | KeyFlags.down
    p.session = 0x1122_3344_5566_7788
    p.agentNonce = 0x99AA_BBCC_DDEE_FF00
    p.seq = 43
    p.keyBitmap = KeyboardState.bitmap(of: [0x08, KeyCode.command])
    return p
  }

  func testGoldenKeyPacketMatchesWindows() throws {
    let key = goldenKey()
    XCTAssertEqual(hex(try XCTUnwrap(TouchProtocol.encode(goldenKeyFields(), key: key))), goldenKeyPacket)
    let p = try XCTUnwrap(TouchProtocol.decode(bytes(goldenKeyPacket), key: key))
    XCTAssertEqual(p.type, .key)
    XCTAssertEqual(p.keyCode, 0x08)
    XCTAssertEqual(p.keyFlags, KeyFlags.event | KeyFlags.down)
    XCTAssertEqual(p.seq, 43)
    XCTAssertEqual(KeyboardState.keys(in: p.keyBitmap), [0x08, KeyCode.command])
  }

  func testBitmapSurvivesNaNPatterns() throws {
    let key = goldenKey()
    let pattern: [UInt8] = [0x01, 0x00, 0x80, 0x7F, 0xFF, 0xFF, 0xFF, 0xFF,
                            0x00, 0x00, 0xC0, 0xFF, 0x01, 0x00, 0x80, 0xFF]
    var p = TouchPacket(type: .key)
    p.keyBitmap = pattern
    let wire = try XCTUnwrap(TouchProtocol.encode(p, key: key))
    let d = try XCTUnwrap(TouchProtocol.decode(wire, key: key))
    XCTAssertEqual(d.keyBitmap, pattern)
    XCTAssertEqual(KeyboardState.bitmap(of: KeyboardState.keys(in: pattern)), pattern)
  }

  func testEventThenSync() {
    var s = KeyboardState()
    let cmd = KeyCode.command
    // Command down, then C down: modifier flags follow.
    XCTAssertEqual(s.apply(keyCode: cmd, flags: KeyFlags.event | KeyFlags.down, bitmap: KeyboardState.bitmap(of: [cmd])),
                   [.down(cmd, autorepeat: false)])
    XCTAssertEqual(s.flags, 0x100 | 0x100000 | 0x8)
    XCTAssertEqual(s.apply(keyCode: 0x08, flags: KeyFlags.event | KeyFlags.down,
                           bitmap: KeyboardState.bitmap(of: [cmd, 0x08])),
                   [.down(0x08, autorepeat: false)])
    // Auto-repeat of a held key; a duplicate down without the flag does nothing.
    XCTAssertEqual(s.apply(keyCode: 0x08, flags: KeyFlags.event | KeyFlags.down | KeyFlags.autorepeat,
                           bitmap: KeyboardState.bitmap(of: [cmd, 0x08])),
                   [.down(0x08, autorepeat: true)])
    XCTAssertEqual(s.apply(keyCode: 0x08, flags: KeyFlags.event | KeyFlags.down,
                           bitmap: KeyboardState.bitmap(of: [cmd, 0x08])), [])
    // Keep-alive with the same bitmap: nothing.
    XCTAssertEqual(s.apply(keyCode: 0, flags: 0, bitmap: KeyboardState.bitmap(of: [cmd, 0x08])), [])
    // The C up was lost: the next packet's bitmap releases it. Then Shift down was lost too.
    XCTAssertEqual(s.apply(keyCode: 0, flags: 0, bitmap: KeyboardState.bitmap(of: [cmd, KeyCode.shift, 0x00])),
                   [.up(0x08), .down(KeyCode.shift, autorepeat: false), .down(0x00, autorepeat: false)])
    // Release all from Windows: ordinary keys first, then modifiers.
    XCTAssertEqual(s.apply(keyCode: 0, flags: KeyFlags.releaseAll, bitmap: [UInt8](repeating: 0, count: 16)),
                   [.up(0x00), .up(cmd), .up(KeyCode.shift)])
    XCTAssertTrue(s.held.isEmpty)
    XCTAssertEqual(s.flags, 0x100)
  }

  func testHangulSequences() {
    var s = KeyboardState()
    let ctrl = KeyCode.control, space = KeyCode.space
    // Control+Space as the receiver sends it for 한/영 (four packets).
    XCTAssertEqual(s.apply(keyCode: ctrl, flags: 3, bitmap: KeyboardState.bitmap(of: [ctrl])), [.down(ctrl, autorepeat: false)])
    XCTAssertEqual(s.apply(keyCode: space, flags: 3, bitmap: KeyboardState.bitmap(of: [ctrl, space])),
                   [.down(space, autorepeat: false)])
    XCTAssertEqual(s.flags & 0x40000, 0x40000, "Control held while Space goes down")
    XCTAssertEqual(s.apply(keyCode: space, flags: 1, bitmap: KeyboardState.bitmap(of: [ctrl])), [.up(space)])
    XCTAssertEqual(s.apply(keyCode: ctrl, flags: 1, bitmap: []), [.up(ctrl)])
    // "Mac에서 직접 전환": no key, held keys untouched.
    _ = s.apply(keyCode: KeyCode.shift, flags: 3, bitmap: KeyboardState.bitmap(of: [KeyCode.shift]))
    XCTAssertEqual(s.apply(keyCode: 0, flags: KeyFlags.inputSource, bitmap: KeyboardState.bitmap(of: [KeyCode.shift])),
                   [.switchInputSource])
    XCTAssertEqual(s.held, [KeyCode.shift])
  }

  func testReleaseAllAndModifiers() {
    var s = KeyboardState()
    _ = s.apply(keyCode: 0, flags: 0, bitmap: KeyboardState.bitmap(of: [0x31, KeyCode.option, KeyCode.rightCommand]))
    XCTAssertEqual(s.flags, 0x100 | 0x80000 | 0x20 | 0x100000 | 0x10)
    XCTAssertEqual(s.releaseAll(), [.up(0x31), .up(KeyCode.rightCommand), .up(KeyCode.option)])
    XCTAssertEqual(s.releaseAll(), [])
    XCTAssertTrue(KeyCode.isModifier(KeyCode.rightShift))
    XCTAssertFalse(KeyCode.isModifier(KeyCode.capsLock), "CapsLock is posted as an ordinary key")
    XCTAssertFalse(KeyCode.isModifier(0x00))
  }

  func testOldAgentsAndReceivers() {
    // Byte 4 = 5 decodes as .key; an unknown type (9) still does not.
    XCTAssertEqual(TouchPacket.keyboardCapable, 16)
    XCTAssertEqual(PacketType(rawValue: 5), .key)
    XCTAssertNil(PacketType(rawValue: 9))
  }

  func testInputSourceToggle() {
    let abc = InputSourceInfo(id: "com.apple.keylayout.ABC", isKorean: false, isLatinLayout: true)
    let us = InputSourceInfo(id: "com.apple.keylayout.US", isKorean: false, isLatinLayout: true)
    let ko = InputSourceInfo(id: "com.apple.inputmethod.Korean.2SetKorean", isKorean: true, isLatinLayout: false)
    let ja = InputSourceInfo(id: "com.apple.inputmethod.Kotoeri.RomajiTyping.Japanese", isKorean: false,
                             isLatinLayout: false)
    let all = [abc, ja, ko, us]
    XCTAssertEqual(InputSourceToggle.target(current: abc.id, sources: all, lastKorean: nil, lastLatin: nil), ko.id)
    XCTAssertEqual(InputSourceToggle.target(current: ko.id, sources: all, lastKorean: nil, lastLatin: nil), abc.id)
    XCTAssertEqual(InputSourceToggle.target(current: ko.id, sources: all, lastKorean: nil, lastLatin: us.id), us.id,
                   "back to the Latin layout used last")
    XCTAssertEqual(InputSourceToggle.target(current: ja.id, sources: all, lastKorean: nil, lastLatin: nil), ko.id,
                   "a third language goes to Korean")
    XCTAssertEqual(InputSourceToggle.target(current: ko.id, sources: all, lastKorean: nil, lastLatin: "gone"), abc.id)
    XCTAssertEqual(InputSourceToggle.target(current: abc.id, sources: [abc, us], lastKorean: nil, lastLatin: nil), us.id,
                   "no Korean source: next source")
    XCTAssertNil(InputSourceToggle.target(current: abc.id, sources: [abc], lastKorean: nil, lastLatin: nil))
    XCTAssertTrue(InputSourceInfo.looksKorean(id: "com.apple.inputmethod.Korean.2SetKorean", languages: ["ko"],
                                              isKeyboardLayout: false))
    XCTAssertTrue(InputSourceInfo.looksKorean(id: "org.youknowone.inputmethod.Gureum.han2", languages: ["ko"],
                                              isKeyboardLayout: false))
    XCTAssertFalse(InputSourceInfo.looksKorean(id: "com.apple.keylayout.2SetHangul", languages: ["ko"],
                                               isKeyboardLayout: true))
    XCTAssertFalse(InputSourceInfo.looksKorean(id: "com.apple.keylayout.ABC", languages: ["en"], isKeyboardLayout: true))
  }
}

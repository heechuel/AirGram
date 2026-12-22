import CryptoKit
import Foundation
import XCTest

@testable import TouchCore

/// Same vectors as the Windows tests (tests/touch_test.cpp): if both pass, the two sides agree on
/// the key derivation, the byte layout and the AES-256-GCM encryption (protocol MTA2).
final class TouchCoreTests: XCTestCase {
  // Printed by touch_test.exe ("golden derive"): PBKDF2 keys of code ABCD-EFGH-JKMN.
  let goldenToMac = "ab179a86590b026903ac39b35148810cca2e2c365b9487d69335dd5e15275e08"
  let goldenToWindows = "b279420aee590cc085a0fbd54bee144951e103c464f232b466f5dbf6fd4be22a"
  // Printed by touch_test.exe ("golden" / "golden pong"), key goldenKey() (KeyFromMaster(00 01 .. 1f)).
  let goldenPacket = "4d5441320101000088776655443322112a00000031f29fd07c5258b9f532bcf440d7884247b0b00d82a0fef59dee86fc21609ad80a4014f7a014bb3b7788c17c2a0feefbbf05c30cd24f527189188b36"
  let goldenPong = "4d5441320302000000ffeeddccbbaa9907000000d0e24e8e26a75f6f0ebbe770de44b8f095fec83ebbb356e33ab25cc4b0792becda096266f1efbb01cd7e7be43d332490e5a9f2dba5a074da07a17e6d"
  // Printed by touch_test.exe ("golden list"): built-in screen + "SPACE AirPlay", version 7, seq 9.
  let goldenList =
    "4d544c320002000000ffeeddccbbaa99090000002a8c76992a5c413818634be4b6b7d2fd54ebe1233ad25ed405a12ca8454c"
    + "4847f05013e98816c97411adfd16d14d4fd1bf17837ea1cd176fa6c6276e3e2219a7ece9def1c372598212a7f4e21250f88e"
    + "4cc721dcadfb7fbdf7f76ac3082b1a77090170fe038720f72a2cc301afeb431dbe64463647b8fca2a12d96ef750f9ebefca3"
    + "a3eb2840c114be646cb6e1b5feecc9957f3d2821e610c6f4b4b5c5048aea1620b70c93d0f87bb14fe621eec89c3e418e7a98"
    + "81fbad3efdb98980b14fe5c53f4f6fcffb54059693746c5d1e412e9d3f19b305c987eb496949af99189ff4a08b20855e7125"
    + "5528a58082fb3c8e5f05554e7047b4db0b8836d4fa5bef74d1a7c1d7ce66c0357594a486da162e9ae2f0fab617360a671703"
    + "9892"
  // Printed by touch_test.exe ("golden ping-rtt"): session 0x1122334455667788, seq 7, RTT 3.5 ms.
  let goldenPing = "4d544132020100008877665544332211070000001ad3f10309467afc28d8520182008b73b47c61bf0ab25a8348f90b3c96afa01772570d23d0c87d961dae14bb758dca79cc0c48e583a0e367bd73a092"

  /// The key of the golden packets: no PBKDF2, so the packet tests stay fast.
  func goldenKey() -> TouchKey { TouchProtocol.keyFromMaster((0..<32).map { UInt8($0) }) }

  func raw(_ k: SymmetricKey) -> String { k.withUnsafeBytes { hex($0) } }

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

  func goldenFields() -> TouchPacket {
    var p = TouchPacket(type: .state)
    p.buttons = TouchPacket.leftButton
    p.clickCount = 2
    p.flags = TouchPacket.pointerValid
    p.session = 0x1122_3344_5566_7788
    p.agentNonce = 0x99AA_BBCC_DDEE_FF00
    p.seq = 42
    p.x = 0.25
    p.y = 0.75
    p.scrollDX = -0.5
    p.scrollDY = 0.125
    p.displayW = 1470
    p.displayH = 956
    return p
  }

  func goldenPongFields() -> TouchPacket {
    var p = TouchPacket(type: .pong)
    p.session = 0x1122_3344_5566_7788
    p.seq = 42
    p.agentNonce = 0x99AA_BBCC_DDEE_FF00
    p.wireSeq = 7
    p.flags = TouchPacket.targetEcho | TouchPacket.keyboardCapable
    return p
  }

  func testHmacRFC4231() {
    let mac1 = HMAC<SHA256>.authenticationCode(
      for: Data("Hi There".utf8), using: SymmetricKey(data: Data(repeating: 0x0b, count: 20)))
    XCTAssertEqual(hex(mac1), "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7")
    let mac2 = HMAC<SHA256>.authenticationCode(
      for: Data("what do ya want for nothing?".utf8), using: SymmetricKey(data: Data("Jefe".utf8)))
    XCTAssertEqual(hex(mac2), "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843")
  }

  /// Well-known PBKDF2-HMAC-SHA256 vectors (same as the Windows tests).
  func testPbkdf2KnownAnswers() throws {
    XCTAssertEqual(hex(try XCTUnwrap(TouchProtocol.pbkdf2SHA256(password: "password", salt: "salt", iterations: 1))),
                   "120fb6cffcf8b32c43e7225256c4f837a86548c92ccc35480805987cb70be17b")
    XCTAssertEqual(hex(try XCTUnwrap(TouchProtocol.pbkdf2SHA256(password: "password", salt: "salt", iterations: 4096))),
                   "c5e478d59288c841aa530db6845c4c8d962893a001ce4e11a4963873aa98134a")
  }

  /// NIST GCM test case 14: zero key and IV, 16 zero bytes.
  func testAesGcmKnownAnswer() throws {
    let box = try AES.GCM.seal(Data(count: 16), using: SymmetricKey(data: Data(count: 32)),
                               nonce: AES.GCM.Nonce(data: Data(count: 12)))
    XCTAssertEqual(hex(box.ciphertext), "cea7403d4d606b6e074ec5d3baf39d18")
    XCTAssertEqual(hex(box.tag), "d0d1c8a799996bf0265b98b5d48ab919")
  }

  func testKeyDerivationMatchesWindows() throws {
    let key = try XCTUnwrap(TouchProtocol.deriveKey(pairingCode: "ABCD-EFGH-JKMN"))
    XCTAssertEqual(raw(key.toMac), goldenToMac)
    XCTAssertEqual(raw(key.toWindows), goldenToWindows)
    let same = try XCTUnwrap(TouchProtocol.deriveKey(pairingCode: "abcd efgh-jkmn"))
    XCTAssertEqual(raw(same.toMac), goldenToMac)
    XCTAssertNil(TouchProtocol.deriveKey(pairingCode: " - "))
  }

  func testGoldenPacketEncode() throws {
    let wire = try XCTUnwrap(TouchProtocol.encode(goldenFields(), key: goldenKey()))
    XCTAssertEqual(wire.count, 80)
    XCTAssertEqual(hex(wire.prefix(20)), "4d5441320101000088776655443322112a000000")
    XCTAssertEqual(hex(wire), goldenPacket)
    XCTAssertEqual(hex(try XCTUnwrap(TouchProtocol.encode(goldenPongFields(), key: goldenKey()))), goldenPong)
  }

  func testGoldenPacketDecode() throws {
    let p = try XCTUnwrap(TouchProtocol.decode(bytes(goldenPacket), key: goldenKey()))
    XCTAssertEqual(p, goldenFields())
    let pong = try XCTUnwrap(TouchProtocol.decode(bytes(goldenPong), key: goldenKey()))
    XCTAssertEqual(pong, goldenPongFields())
  }

  func testRejectsTamperingWrongKeyAndSize() throws {
    let key = goldenKey()
    let wire = bytes(goldenPacket)
    for i in 0..<wire.count {
      var t = wire
      t[i] ^= 0x01
      XCTAssertNil(TouchProtocol.decode(t, key: key), "byte \(i) flipped")
    }
    var otherMaster = (0..<32).map { UInt8($0) }
    otherMaster[0] = 0xFF
    XCTAssertNil(TouchProtocol.decode(wire, key: TouchProtocol.keyFromMaster(otherMaster)))
    XCTAssertNil(TouchProtocol.decode(wire.prefix(79), key: key))
    XCTAssertNil(TouchProtocol.decode(wire + Data([0]), key: key))
    // Direction keys are not interchangeable, and a relabelled direction does not decrypt.
    XCTAssertNil(TouchProtocol.decode(wire, key: TouchKey(toMac: key.toWindows, toWindows: key.toMac)))
    var relabelled = wire
    relabelled[5] = TouchProtocol.dirToWindows
    XCTAssertNil(TouchProtocol.decode(relabelled, key: key))
  }

  func testLegacyPacketsAreNoticedNotTrusted() {
    var old = Data("MTA1".utf8)
    old.append(Data(count: 52))
    XCTAssertTrue(TouchProtocol.isLegacy(old))
    XCTAssertNil(TouchProtocol.decode(old, key: goldenKey()))
    XCTAssertTrue(TouchProtocol.isLegacy(Data("MTL1....".utf8)))
    XCTAssertFalse(TouchProtocol.isLegacy(bytes(goldenPacket)))
  }

  func testRoundTripAllTypes() throws {
    let key = goldenKey()
    for type in [PacketType.state, .ping, .pong, .listRequest, .key] {
      var p = goldenFields()
      p.type = type
      if type == .pong { p.wireSeq = 3 }
      XCTAssertEqual(TouchProtocol.decode(try XCTUnwrap(TouchProtocol.encode(p, key: key)), key: key), p)
    }
  }

  func testReplayGuard() {
    var g = ReplayGuard(capacity: 2)
    XCTAssertTrue(g.accept(session: 1, seq: 5))
    XCTAssertFalse(g.accept(session: 1, seq: 5), "same seq")
    XCTAssertFalse(g.accept(session: 1, seq: 4), "older seq")
    XCTAssertTrue(g.accept(session: 1, seq: 6))
    XCTAssertEqual(g.check(session: 2, seq: 1), .accepted, "other session has its own counter")
    XCTAssertEqual(g.check(session: 3, seq: 1), .acceptedOverCapacity, "evicts session 1: the agent renews its nonce")
    XCTAssertTrue(g.accept(session: 2, seq: 2))
    XCTAssertFalse(g.accept(session: 3, seq: 1))
  }

  func testPairingCode() throws {
    XCTAssertEqual(Pairing.alphabet.count, 31)
    for c in "ILO01" { XCTAssertFalse(Pairing.alphabet.contains(c)) }
    XCTAssertEqual(Pairing.normalize("abcd-efgh jkmn"), "ABCDEFGHJKMN")
    XCTAssertEqual(Pairing.format("abcdefghjkmn"), "ABCD-EFGH-JKMN")
    XCTAssertTrue(Pairing.isValid("abcd-efgh-jkmn"))
    XCTAssertFalse(Pairing.isValid("ABCD-EFGH-JKM"), "too short")
    XCTAssertFalse(Pairing.isValid("ABCD-EFGH-JKM0"), "look-alike symbol")
    var seen = Set<String>()
    for _ in 0..<50 {
      let code = Pairing.generate()
      XCTAssertTrue(Pairing.isValid(code), code)
      XCTAssertEqual(code.count, 14)
      seen.insert(code)
    }
    XCTAssertEqual(seen.count, 50, "codes are random")
  }

  func testPairingStorageIsPrivate() throws {
    let dir = FileManager.default.temporaryDirectory.appendingPathComponent("mta-test-\(UUID().uuidString)")
    defer { try? FileManager.default.removeItem(at: dir) }
    let url = dir.appendingPathComponent("sub/pairing-code")
    let first = try Pairing.loadOrCreate(url: url)
    XCTAssertTrue(first.created)
    let again = try Pairing.loadOrCreate(url: url)
    XCTAssertFalse(again.created)
    XCTAssertEqual(again.code, first.code)
    let attrs = try FileManager.default.attributesOfItem(atPath: url.path)
    XCTAssertEqual((attrs[.posixPermissions] as? NSNumber)?.intValue, 0o600)
    let renewed = try Pairing.loadOrCreate(forceNew: true, url: url)
    XCTAssertTrue(renewed.created)
    XCTAssertNotEqual(renewed.code, first.code)

    // --persist keeps the stored code; --rotate-token replaces it; --forget-token deletes it.
    let persisted = try Pairing.code(for: .persist, url: url)
    XCTAssertEqual(persisted.code, renewed.code)
    XCTAssertTrue(persisted.stored)
    XCTAssertFalse(persisted.created)
    let rotated = try Pairing.code(for: .rotate, url: url)
    XCTAssertNotEqual(rotated.code, renewed.code)
    XCTAssertEqual(Pairing.load(from: url), rotated.code)
    XCTAssertTrue(try Pairing.forget(url: url))
    XCTAssertFalse(Pairing.isStored(url: url))
    XCTAssertFalse(try Pairing.forget(url: url))
  }

  // Default: a new code every run, never written to disk.
  func testOneTimePairingCodeIsNeverStored() throws {
    let dir = FileManager.default.temporaryDirectory.appendingPathComponent("mta-test-\(UUID().uuidString)")
    defer { try? FileManager.default.removeItem(at: dir) }
    let url = dir.appendingPathComponent("pairing-code")
    let a = try Pairing.code(for: .oneTime, url: url)
    let b = try Pairing.code(for: .oneTime, url: url)
    XCTAssertTrue(Pairing.isValid(a.code))
    XCTAssertNotEqual(a.code, b.code)
    XCTAssertFalse(a.stored)
    XCTAssertFalse(FileManager.default.fileExists(atPath: dir.path))
  }

  func testAddressFilter() {
    for local in ["192.168.0.5", "10.1.2.3", "172.16.0.1", "172.31.255.1", "169.254.10.20", "127.0.0.1", "::1",
                  "fe80::1c2b:3d4e:5f60:7a8b%en0", "fd12:3456::1", "::ffff:192.168.0.5"] {
      XCTAssertTrue(AddressFilter.isLocal(local), local)
    }
    for remote in ["8.8.8.8", "172.32.0.1", "11.0.0.1", "2001:db8::1", "::ffff:8.8.8.8", "not-an-ip"] {
      XCTAssertFalse(AddressFilter.isLocal(remote), remote)
    }
  }

  // F1 > 입력 제어 > 터치 대상 (TouchPacket.targetBuiltin) -> display.
  func testDisplaySelection() {
    let builtin = DisplayInfo(id: 1, name: "Built-in Retina Display", isBuiltin: true, isMain: true)
    let airplay = DisplayInfo(id: 7, name: "DESKTOP-EXAMPLE AirPlay")
    let hdmi = DisplayInfo(id: 5, name: "LG HDR 4K")

    XCTAssertEqual(TouchTargetMode(flags: 0), .airplay)
    XCTAssertEqual(TouchTargetMode(flags: TouchPacket.pointerValid | TouchPacket.targetBuiltin), .builtin)

    // Extended display: the AirPlay display; built-in mode: the MacBook screen.
    XCTAssertEqual(DisplaySelection.choose(.airplay, among: [builtin, airplay])?.id, 7)
    XCTAssertEqual(DisplaySelection.choose(.builtin, among: [builtin, airplay])?.id, 1)

    // Same-screen mirroring: the AirPlay display mirrors the built-in one -> fall back to it.
    var mirror = airplay
    mirror.mirrorsID = 1
    XCTAssertEqual(DisplaySelection.choose(.airplay, among: [builtin, mirror])?.id, 1)
    XCTAssertEqual(DisplaySelection.choose(.airplay, among: [builtin])?.id, 1)

    // Several extended displays: the one named after the receiver ("… AirPlay").
    XCTAssertEqual(DisplaySelection.choose(.airplay, among: [builtin, hdmi, airplay])?.id, 7)

    // Lid closed (no built-in screen): built-in mode uses the main display.
    var mainHdmi = hdmi
    mainHdmi.isMain = true
    XCTAssertEqual(DisplaySelection.choose(.builtin, among: [mainHdmi, airplay])?.id, 5)
    XCTAssertNil(DisplaySelection.choose(.airplay, among: []))
  }

  /// 1.2: Ping carries the receiver's RTT (body x), Pong the paused flag.
  func testGoldenPingRttAndPausedFlag() throws {
    let key = goldenKey()
    var ping = TouchPacket(type: .ping)
    ping.session = 0x1122_3344_5566_7788
    ping.seq = 7
    ping.pingRTTms = 3.5
    XCTAssertEqual(hex(try XCTUnwrap(TouchProtocol.encode(ping, key: key))), goldenPing)
    let d = try XCTUnwrap(TouchProtocol.decode(bytes(goldenPing), key: key))
    XCTAssertEqual(d.pingRTTms, 3.5)
    XCTAssertEqual(d.targetDisplay, 0)

    var pong = TouchPacket(type: .pong)
    pong.flags = TouchPacket.targetEcho | TouchPacket.agentPaused
    pong.wireSeq = 1
    let back = try XCTUnwrap(TouchProtocol.decode(try XCTUnwrap(TouchProtocol.encode(pong, key: key)), key: key))
    XCTAssertEqual(back.flags, 0x0C)
  }

  func testPongEchoFlagRoundTrip() throws {
    let key = goldenKey()
    var p = TouchPacket(type: .pong)
    p.flags = TouchPacket.targetEcho | TouchPacket.targetBuiltin
    p.displayW = 1470
    p.displayH = 956
    let d = try XCTUnwrap(TouchProtocol.decode(try XCTUnwrap(TouchProtocol.encode(p, key: key)), key: key))
    XCTAssertEqual(d.flags, 6)
    XCTAssertEqual(TouchTargetMode(flags: d.flags), .builtin)
  }

  func goldenDisplays() -> [MacDisplay] {
    [MacDisplay(id: 1, name: "Built-in Retina Display", w: 1470, h: 956, pw: 2940, ph: 1912, builtin: true, main: true),
     MacDisplay(id: 0x4280_A1C3, name: "SPACE AirPlay", w: 1920, h: 1080, pw: 1920, ph: 1080)]
  }

  // Same bytes as the Windows side (EncodeDisplayList in tests/touch_test.cpp).
  func testGoldenDisplayListEncode() throws {
    let wire = DisplayListMessage.encode(session: 0x1122_3344_5566_7788, agentNonce: 0x99AA_BBCC_DDEE_FF00,
                                         version: 7, wireSeq: 9, displays: goldenDisplays(), key: goldenKey())
    XCTAssertEqual(hex(try XCTUnwrap(wire)), goldenList)
  }

  func testGoldenDisplayListDecodeAndTamper() throws {
    let key = goldenKey()
    let wire = bytes(goldenList)
    let d = try XCTUnwrap(DisplayListMessage.decode(wire, key: key))
    XCTAssertEqual(d.session, 0x1122_3344_5566_7788)
    XCTAssertEqual(d.agentNonce, 0x99AA_BBCC_DDEE_FF00)
    XCTAssertEqual(d.version, 7)
    XCTAssertEqual(d.wireSeq, 9)
    XCTAssertEqual(d.displays, goldenDisplays())
    for i in [0, 5, 16, 40, wire.count - 1] {
      var t = wire
      t[i] ^= 1
      XCTAssertNil(DisplayListMessage.decode(t, key: key), "byte \(i) flipped")
    }
    XCTAssertNil(DisplayListMessage.decode(wire.prefix(wire.count - 1), key: key))
    XCTAssertNil(DisplayListMessage.decode(wire, key: TouchKey(toMac: key.toWindows, toWindows: key.toMac)))
  }

  func testDisplayListEscapingAndSizeLimit() throws {
    let key = goldenKey()
    XCTAssertEqual(DisplayListMessage.quote("a\"b\\c\n\u{01}/Ü"), "\"a\\\"b\\\\c\\n\\u0001/Ü\"")
    let many = (1...40).map { MacDisplay(id: UInt32($0), name: String(repeating: "Display ", count: 12), w: 1920, h: 1080) }
    let wire = try XCTUnwrap(DisplayListMessage.encode(session: 1, agentNonce: 2, version: 3, wireSeq: 1,
                                                       displays: many, key: key))
    XCTAssertLessThanOrEqual(wire.count, DisplayListMessage.maxSize)
    let d = try XCTUnwrap(DisplayListMessage.decode(wire, key: key))
    XCTAssertFalse(d.displays.isEmpty)
    XCTAssertTrue(d.displays.allSatisfy { $0.name.count <= 40 })
  }

  func testDisplayListStateVersion() {
    var s = DisplayListState()
    XCTAssertTrue(s.update(goldenDisplays()))
    XCTAssertEqual(s.version, 1)
    XCTAssertFalse(s.update(goldenDisplays()), "same list: same version")
    var hdmi = goldenDisplays()
    hdmi.append(MacDisplay(id: 5, name: "LG HDR 4K", w: 2560, h: 1440))
    XCTAssertTrue(s.update(hdmi))
    XCTAssertEqual(s.version, 2)
    hdmi[2].w = 1920  // resolution changed
    XCTAssertTrue(s.update(hdmi))
    XCTAssertEqual(s.version, 3)
  }

  // A display picked on the receiver by ID; gone -> automatic (AirPlay display first, not HDMI).
  func testTargetDisplaySelection() {
    let list = [DisplayInfo(id: 1, name: "Built-in Retina Display", isBuiltin: true, isMain: true),
                DisplayInfo(id: 5, name: "LG HDR 4K"), DisplayInfo(id: 7, name: "SPACE AirPlay")]
    XCTAssertEqual(DisplaySelection.choose(target: 5, mode: .airplay, among: list)?.id, 5)
    XCTAssertEqual(DisplaySelection.choose(target: 1, mode: .airplay, among: list)?.id, 1)
    XCTAssertEqual(DisplaySelection.choose(target: 0, mode: .airplay, among: list)?.id, 7)
    XCTAssertEqual(DisplaySelection.choose(target: 9, mode: .airplay, among: list)?.id, 7, "unplugged -> automatic")
    XCTAssertEqual(DisplaySelection.choose(target: 0, mode: .builtin, among: list)?.id, 1)
  }

  func testPongListFieldsRoundTrip() throws {
    let key = goldenKey()
    var p = TouchPacket(type: .pong)
    p.flags = TouchPacket.targetEcho
    p.listVersion = 0xDEAD_BEEF
    p.chosenDisplay = 0x4280_A1C3
    p.displayW = 2560
    p.displayH = 1440
    let d = try XCTUnwrap(TouchProtocol.decode(try XCTUnwrap(TouchProtocol.encode(p, key: key)), key: key))
    XCTAssertEqual(d.listVersion, 0xDEAD_BEEF)
    XCTAssertEqual(d.chosenDisplay, 0x4280_A1C3)
    var s = TouchPacket(type: .state)
    s.targetDisplay = 0x4280_A1C3
    XCTAssertEqual(s.displayW, 0xA1C3)
    XCTAssertEqual(s.displayH, 0x4280)
    XCTAssertEqual(s.targetDisplay, 0x4280_A1C3)
    // The golden State packet's bytes 44..47 read as a target display ID (layout unchanged).
    XCTAssertEqual(goldenFields().targetDisplay, 0x03BC_05BE)
  }
}

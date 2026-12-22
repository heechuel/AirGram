import CryptoKit
import Foundation
import XCTest

@testable import AgentKit
@testable import TouchCore

/// Menu bar status rules, the login item plist, and the agent's 1.2 behaviour over real UDP on
/// the loopback interface: Pong paused flag, RTT taken from Ping, new pairing code (rekey).
/// No mouse events are posted (injection stays disabled).
final class AgentKitTests: XCTestCase {
  // MARK: Status

  func receiver(_ at: UInt64, rtt: Float = 4) -> ReceiverInfo {
    ReceiverInfo(address: "192.168.0.12", lastPing: at, rttMs: rtt, display: 1, displayW: 1470, displayH: 956)
  }

  func testStatusPriorityAndLiveness() {
    let now: UInt64 = 100_000_000_000
    var s = AgentSnapshot()
    XCTAssertEqual(AgentStatus.from(s, accessibilityTrusted: true, now: now), .waiting)
    s.receiver = receiver(now - 1_000_000_000)
    XCTAssertEqual(AgentStatus.from(s, accessibilityTrusted: true, now: now), .connected(receiver(now - 1_000_000_000)))
    s.receiver = receiver(now - 3_500_000_000)  // silent for 3.5 s
    XCTAssertEqual(AgentStatus.from(s, accessibilityTrusted: true, now: now), .waiting)
    s.receiver = receiver(now)
    s.paused = true
    XCTAssertEqual(AgentStatus.from(s, accessibilityTrusted: true, now: now), .paused(connected: true))
    XCTAssertEqual(AgentStatus.from(s, accessibilityTrusted: false, now: now), .needsAccessibility)
    s.failure = "UDP 47800: address in use"
    XCTAssertEqual(AgentStatus.from(s, accessibilityTrusted: false, now: now), .failed("UDP 47800: address in use"))
  }

  func testStatusTitlesAndIcons() {
    XCTAssertEqual(AgentStatus.waiting.title(port: 47800), "대기 중 · UDP 47800")
    XCTAssertEqual(AgentStatus.connected(receiver(0, rtt: 3.6)).title(port: 47800), "연결됨 · 192.168.0.12 · 4 ms")
    XCTAssertEqual(AgentStatus.connected(receiver(0, rtt: 0)).title(port: 47800), "연결됨 · 192.168.0.12")
    XCTAssertEqual(AgentStatus.waiting.symbolName, "hand.tap")
    XCTAssertEqual(AgentStatus.connected(receiver(0)).symbolName, "hand.tap.fill")
    XCTAssertEqual(AgentStatus.paused(connected: false).symbolName, "pause.circle")
    XCTAssertEqual(AgentStatus.needsAccessibility.symbolName, "exclamationmark.triangle")
  }

  func testMenuDisplayLabel() {
    let d = MacDisplay(id: 1, name: "Built-in Retina Display", w: 1470, h: 956, pw: 2940, ph: 1912, builtin: true, main: true)
    XCTAssertEqual(menuLabel(d), "Built-in Retina Display — 1470×956 pt (2940×1912 px) · 내장 · 메인")
    XCTAssertEqual(menuLabel(MacDisplay(id: 7, name: "", w: 1920, h: 1080, mirrors: 1)), "디스플레이 7 — 1920×1080 pt · 미러링")
  }

  // MARK: Login item

  func testLoginItemPlist() throws {
    let dir = FileManager.default.temporaryDirectory.appendingPathComponent("AgentKitTests-\(UUID().uuidString)")
    defer { try? FileManager.default.removeItem(at: dir) }
    let item = LoginItem(label: "local.test.MacTouchAgent", executablePath: "/Applications/MacTouchAgent.app/Contents/MacOS/MacTouchAgent",
                         directory: dir, logPath: dir.appendingPathComponent("logs/agent.log").path)
    XCTAssertFalse(item.isEnabled)
    XCTAssertFalse(item.needsUpdate)
    try item.enable()
    XCTAssertTrue(item.isEnabled)
    XCTAssertEqual(item.installedProgram(), item.executablePath)
    XCTAssertFalse(item.needsUpdate)
    let obj = try XCTUnwrap(PropertyListSerialization.propertyList(from: Data(contentsOf: item.plistURL), format: nil)
      as? [String: Any])
    XCTAssertEqual(obj["Label"] as? String, "local.test.MacTouchAgent")
    XCTAssertEqual(obj["RunAtLoad"] as? Bool, true)
    XCTAssertEqual((obj["KeepAlive"] as? [String: Bool])?["SuccessfulExit"], false, "restart after a crash only")

    let moved = LoginItem(label: item.label, executablePath: "/Users/x/Applications/MacTouchAgent.app/Contents/MacOS/MacTouchAgent",
                          directory: dir, logPath: item.logPath)
    XCTAssertTrue(moved.needsUpdate, "app moved: the plist must be rewritten")
    try item.disable()
    XCTAssertFalse(item.isEnabled)
    XCTAssertNoThrow(try item.disable(), "disabling twice is fine")
  }

  // MARK: Agent over UDP

  struct Peer {
    let fd: Int32
    let port: UInt16

    init(agentPort: UInt16) {
      fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP)
      var tv = timeval(tv_sec: 0, tv_usec: 300_000)
      setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, socklen_t(MemoryLayout<timeval>.size))
      port = agentPort
    }

    func close() { Darwin.close(fd) }

    func send(_ data: Data) {
      var a = sockaddr_in()
      a.sin_family = sa_family_t(AF_INET)
      a.sin_port = port.bigEndian
      a.sin_addr.s_addr = inet_addr("127.0.0.1")
      _ = data.withUnsafeBytes { buf in
        withUnsafePointer(to: &a) {
          $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
            sendto(fd, buf.baseAddress, data.count, 0, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
          }
        }
      }
    }

    func receive() -> Data? {
      var buf = [UInt8](repeating: 0, count: 1500)
      let n = recv(fd, &buf, buf.count, 0)
      return n > 0 ? Data(buf[0..<n]) : nil
    }

    /// Sends a Ping (a few tries: the listener may still be starting) and returns the Pong.
    func pong(key: TouchKey, seq: UInt32, rtt: Float) -> TouchPacket? {
      for _ in 0..<10 {
        var p = TouchPacket(type: .ping)
        p.session = 0x0102_0304_0506_0708
        p.seq = seq
        p.pingRTTms = rtt
        guard let wire = TouchProtocol.encode(p, key: key) else { return nil }
        send(wire)
        if let d = receive(), let r = TouchProtocol.decode(d, key: key), r.type == .pong, r.seq == seq { return r }
      }
      return nil
    }
  }

  func testPausedFlagRttAndRekey() throws {
    let codeA = "ABCD-EFGH-JKMN", codeB = "WXYZ-2345-6789"
    let keyA = try XCTUnwrap(TouchProtocol.deriveKey(pairingCode: codeA))
    let keyB = try XCTUnwrap(TouchProtocol.deriveKey(pairingCode: codeB))
    let queue = DispatchQueue(label: "AgentKitTests.agent")
    let registry = DisplayRegistry(queue: queue)  // not started: empty list, no NSScreen needed
    let injector = Injector(target: .main, registry: registry, invertScroll: false, verbose: false)
    let agent = Agent(key: keyA, queue: queue, injector: injector, registry: registry, verbose: false)
    agent.setInjectionAllowed(false)  // never post mouse events from a test
    let port = UInt16.random(in: 40_000...60_000)
    try agent.start(port: port)
    defer { agent.stop() }
    let peer = Peer(agentPort: port)
    defer { peer.close() }

    let first = try XCTUnwrap(peer.pong(key: keyA, seq: 1, rtt: 0), "Pong for the current code")
    XCTAssertEqual(first.flags & TouchPacket.agentPaused, 0)
    XCTAssertNotEqual(first.flags & TouchPacket.targetEcho, 0)
    _ = peer.pong(key: keyA, seq: 2, rtt: 3.5)
    XCTAssertEqual(agent.snapshot().receiver?.rttMs, 3.5, "RTT from the receiver's Ping")
    XCTAssertEqual(agent.snapshot().receiver?.address, "127.0.0.1")

    agent.setPaused(true)
    let paused = try XCTUnwrap(peer.pong(key: keyA, seq: 3, rtt: 3.5))
    XCTAssertNotEqual(paused.flags & TouchPacket.agentPaused, 0, "paused flag in Pong")
    XCTAssertTrue(agent.snapshot().paused)
    agent.setPaused(false)
    XCTAssertEqual(try XCTUnwrap(peer.pong(key: keyA, seq: 4, rtt: 0)).flags & TouchPacket.agentPaused, 0)

    // New pairing code: the old one gets no answer at all, the new one a Pong with a new nonce.
    agent.rekey(keyB)
    XCTAssertNil(agent.snapshot().receiver, "receiver forgotten until it pairs again")
    XCTAssertNil(peer.pong(key: keyA, seq: 5, rtt: 0), "old code refused")
    let renewed = try XCTUnwrap(peer.pong(key: keyB, seq: 6, rtt: 0), "new code answered")
    XCTAssertNotEqual(renewed.agentNonce, first.agentNonce, "new agent nonce: old State packets are void")
    XCTAssertGreaterThan(renewed.wireSeq, 0, "Pong header seq: the agent's own counter")

    // A 1.x receiver (MTA1 packets) gets no answer, only the "update to 2.0" notice.
    var old = Data("MTA1".utf8)
    old.append(Data(count: 52))
    peer.send(old)
    var noticed = false
    for _ in 0..<50 where !noticed {
      noticed = agent.snapshot().legacyReceiver == "127.0.0.1"
      if !noticed { Thread.sleep(forTimeInterval: 0.02) }
    }
    XCTAssertTrue(noticed, "MTA1 noticed")
    XCTAssertNotNil(peer.pong(key: keyB, seq: 7, rtt: 0), "a valid Ping still works after the rejected sender")
    XCTAssertNil(agent.snapshot().legacyReceiver, "notice cleared by a 2.0 packet")
  }
}

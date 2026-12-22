import CryptoKit
import Foundation
import Network
import TouchCore

public func logLine(_ message: String) {
  let f = DateFormatter()
  f.dateFormat = "HH:mm:ss.SSS"
  FileHandle.standardError.write(Data("[\(f.string(from: Date()))] \(message)\n".utf8))
}

extension AddressFilter {
  static func isLocal(_ host: NWEndpoint.Host) -> Bool {
    switch host {
    case .ipv4(let a): return isLocal(bytes: [UInt8](a.rawValue))
    case .ipv6(let a): return isLocal(bytes: [UInt8](a.rawValue))
    default: return false  // names never arrive on a UDP listener; refuse anyway
    }
  }
}

/// What the agent last heard from a receiver (for the menu bar status line).
public struct ReceiverInfo: Equatable {
  public var address: String
  public var lastPing: UInt64  // DispatchTime uptime ns
  public var rttMs: Float      // the receiver's own measurement (Ping bytes 28..31), 0 = none yet
  public var display: UInt32   // CGDirectDisplayID the touches land on
  public var displayW: UInt16
  public var displayH: UInt16

  public init(address: String, lastPing: UInt64, rttMs: Float, display: UInt32, displayW: UInt16, displayH: UInt16) {
    self.address = address
    self.lastPing = lastPing
    self.rttMs = rttMs
    self.display = display
    self.displayW = displayW
    self.displayH = displayH
  }
}

/// Thread-safe copy of the agent's state.
public struct AgentSnapshot {
  public var listening = false
  public var failure: String?
  public var paused = false
  public var injectionAllowed = true
  public var receiver: ReceiverInfo?
  public var displays: [MacDisplay] = []
  public var droppedPackets = 0
  /// Address of a receiver that sent 1.x (MTA1) packets: it needs the 2.0 update. Cleared by the
  /// next valid packet.
  public var legacyReceiver: String?
}

/// UDP server: verifies packets, answers Ping with Pong and ListRequest with the display list,
/// forwards fresh State packets to the injector. Everything runs on one serial queue, except key
/// injection: verified Key packets go to the KeyInjector on the main thread (1.4).
public final class Agent {
  /// Audit N-4: connections whose packets fail verification are cancelled at once; others are
  /// cancelled after `idleNs` without a valid packet (a receiver pings every second), and at most
  /// `maxConnections` are kept (the oldest goes first).
  public static let idleNs: UInt64 = 30_000_000_000
  public static let maxConnections = 64

  public let queue: DispatchQueue
  private var key: TouchKey
  private var nonce: UInt64
  /// The agent's own send counter (Pong and display list header seq, part of the GCM nonce).
  private var sendSeq: UInt32 = 0
  private struct Tracked {
    let conn: NWConnection
    var lastValid: UInt64
  }
  private var connections: [ObjectIdentifier: Tracked] = [:]
  private var legacyReceiver: String?
  private let injector: Injector
  private let keys: KeyInjector?
  private let registry: DisplayRegistry
  private let verbose: Bool
  private var replay = ReplayGuard(capacity: 16)
  private var keyReplay = ReplayGuard(capacity: 16)
  private var listener: NWListener?
  private var watchdog: DispatchSourceTimer?
  private var knownSessions = Set<UInt64>()
  private var dropped = 0
  private var listening = false
  private var failure: String?
  private var paused = false
  private var injectionAllowed = true
  private var receiver: ReceiverInfo?

  /// Called on the agent queue when the UDP listener fails (port in use, …). The CLI exits; the
  /// app shows the error in its menu.
  public var onListenerFailure: ((String) -> Void)?

  /// `keyInjector` nil: Key packets are ignored and Pongs do not announce keyboard support.
  public init(key: TouchKey, queue: DispatchQueue, injector: Injector, registry: DisplayRegistry, verbose: Bool,
              keyInjector: KeyInjector? = nil) {
    self.key = key
    self.queue = queue
    self.injector = injector
    self.keys = keyInjector
    self.registry = registry
    self.verbose = verbose
    nonce = Agent.newNonce()
  }

  static func newNonce() -> UInt64 {
    var n: UInt64 = 0
    while n == 0 { n = UInt64.random(in: UInt64.min...UInt64.max) }  // SystemRandomNumberGenerator
    return n
  }

  public func start(port: UInt16) throws {
    guard let p = NWEndpoint.Port(rawValue: port) else { throw POSIXError(.EINVAL) }
    let params = NWParameters.udp
    params.allowLocalEndpointReuse = true
    let l = try NWListener(using: params, on: p)  // IPv4 and IPv6 (incl. link-local)
    l.stateUpdateHandler = { [weak self] state in
      guard let self = self else { return }
      switch state {
      case .ready:
        self.listening = true
        self.failure = nil
        logLine("Listening on UDP \(port) (IPv4 + IPv6)")
      case .failed(let error):
        self.listening = false
        let text = "UDP \(port): \(error)"
        self.failure = text
        logLine("UDP listener failed: \(error). Is another mac-touch-agent running?")
        self.onListenerFailure?(text)
      case .waiting(let error): logLine("UDP listener waiting: \(error) (Local Network permission?)")
      default: break
      }
    }
    l.newConnectionHandler = { [weak self] conn in self?.accept(conn) }
    l.start(queue: queue)
    listener = l

    let t = DispatchSource.makeTimerSource(queue: queue)
    t.schedule(deadline: .now() + .milliseconds(100), repeating: .milliseconds(100))
    var ticks = 0
    t.setEventHandler { [weak self] in
      guard let self = self else { return }
      self.injector.checkTimeout()
      ticks += 1
      if ticks % 10 == 0 { self.dropIdleConnections() }
    }
    t.resume()
    watchdog = t
  }

  /// Any thread except the agent queue. Stops listening and lets go of held buttons.
  public func stop() {
    queue.sync {
      injector.releaseAll()
      listener?.cancel()
      listener = nil
      for t in connections.values { t.conn.cancel() }
      connections.removeAll()
      watchdog?.cancel()
      watchdog = nil
      listening = false
    }
    keys?.releaseAllOnMain()
  }

  /// Any thread except the agent queue. Switches to a new pairing key with a new agent nonce, so
  /// every packet signed with the old code (and every State bound to the old nonce) is refused from
  /// now on. The receiver shows "응답 없음" until the new code is entered on Windows.
  public func rekey(_ newKey: TouchKey) {
    queue.sync {
      injector.releaseAll()
      key = newKey
      renewNonce()
      receiver = nil
      dropped = 0
      legacyReceiver = nil
      logLine("Pairing code replaced: the receiver must enter the new code")
    }
    keys?.releaseAllOnMain()
  }

  /// Agent queue. A new agent nonce: every State / Key packet bound to the old one is refused, and
  /// the replay records start empty. The receiver learns the new nonce from its next Pong (within a
  /// second). Also restarts the send counter, which is only unique per nonce.
  private func renewNonce() {
    nonce = Agent.newNonce()
    sendSeq = 0
    replay = ReplayGuard(capacity: 16)
    keyReplay = ReplayGuard(capacity: 16)
    knownSessions.removeAll()
  }

  /// Agent queue. The next header seq for a Mac -> Windows message; a new nonce before it wraps.
  private func nextSendSeq() -> UInt32 {
    if sendSeq == UInt32.max { renewNonce() }
    sendSeq += 1
    return sendSeq
  }

  /// Any thread except the agent queue. Paused: State packets are ignored (held buttons released
  /// at once); Ping and ListRequest are still answered, with the paused flag, so the receiver stays
  /// connected and shows the pause.
  public func setPaused(_ on: Bool) {
    queue.sync {
      guard paused != on else { return }
      paused = on
      if on { injector.releaseAll() }
      logLine(on ? "Touch / keyboard control paused" : "Touch / keyboard control resumed")
    }
    if on { keys?.releaseAllOnMain() }
  }

  /// Any thread except the agent queue. False while the Accessibility permission is missing:
  /// State is not applied.
  public func setInjectionAllowed(_ on: Bool) {
    queue.sync {
      guard injectionAllowed != on else { return }
      injectionAllowed = on
      if !on { injector.releaseAll() }
    }
    if !on { keys?.releaseAllOnMain() }
  }

  /// Any thread except the agent queue.
  public func snapshot() -> AgentSnapshot {
    queue.sync {
      AgentSnapshot(listening: listening, failure: failure, paused: paused, injectionAllowed: injectionAllowed,
                    receiver: receiver, displays: registry.displays, droppedPackets: dropped,
                    legacyReceiver: legacyReceiver)
    }
  }

  private func accept(_ conn: NWConnection) {
    guard case let .hostPort(host, _) = conn.endpoint, AddressFilter.isLocal(host) else {
      logLine("Ignored packets from \(conn.endpoint) (not a local network address)")
      conn.cancel()
      return
    }
    if verbose { logLine("New sender endpoint \(conn.endpoint)") }
    let id = ObjectIdentifier(conn)
    conn.stateUpdateHandler = { [weak self] state in
      switch state {
      case .failed: conn.cancel()
      case .cancelled: self?.connections[id] = nil
      default: break
      }
    }
    while connections.count >= Agent.maxConnections,
          let oldest = connections.min(by: { $0.value.lastValid < $1.value.lastValid }) {
      oldest.value.conn.cancel()
      connections[oldest.key] = nil
    }
    connections[id] = Tracked(conn: conn, lastValid: DispatchTime.now().uptimeNanoseconds)
    conn.start(queue: queue)
    receive(on: conn)
  }

  /// Agent queue: cancels connections without a valid packet for `idleNs`.
  private func dropIdleConnections() {
    let now = DispatchTime.now().uptimeNanoseconds
    for (id, t) in connections where now >= t.lastValid && now - t.lastValid > Agent.idleNs {
      t.conn.cancel()
      connections[id] = nil
    }
  }

  /// Agent queue: verification failed, so this sender has no business here (N-4).
  private func reject(_ conn: NWConnection) {
    conn.cancel()
    connections[ObjectIdentifier(conn)] = nil
  }

  private func receive(on conn: NWConnection) {
    conn.receiveMessage { [weak self] data, _, _, error in
      guard let self = self else { return }
      if let data = data, !data.isEmpty { self.handle(data, from: conn) }
      if error == nil, self.connections[ObjectIdentifier(conn)] != nil {
        self.receive(on: conn)
      } else {
        conn.cancel()
      }
    }
  }

  /// "192.168.0.5" (also for IPv4-mapped IPv6), "fe80::…%en0" for IPv6.
  static func hostText(_ endpoint: NWEndpoint) -> String {
    guard case let .hostPort(host, _) = endpoint else { return "\(endpoint)" }
    switch host {
    case .ipv4(let a):
      return a.rawValue.map { String($0) }.joined(separator: ".")
    case .ipv6(let a):
      let b = [UInt8](a.rawValue)
      if b.count == 16 && b[0..<10].allSatisfy({ $0 == 0 }) && b[10] == 0xff && b[11] == 0xff {
        return b[12..<16].map { String($0) }.joined(separator: ".")
      }
      return "\(a)"
    default:
      return "\(host)"
    }
  }

  private func handle(_ data: Data, from conn: NWConnection) {
    guard let p = TouchProtocol.decode(data, key: key) else {
      dropped += 1
      if TouchProtocol.isLegacy(data) {
        let address = Agent.hostText(conn.endpoint)
        if legacyReceiver != address {
          logLine("1.x packets (MTA1) from \(conn.endpoint): update the Windows receiver to 2.0")
        }
        legacyReceiver = address
      } else if verbose || dropped == 1 || dropped % 100 == 0 {
        logLine("Dropped \(dropped) packet(s) that failed verification from \(conn.endpoint) (pairing code mismatch?)")
      }
      reject(conn)
      return
    }
    connections[ObjectIdentifier(conn)]?.lastValid = DispatchTime.now().uptimeNanoseconds
    legacyReceiver = nil
    switch p.type {
    case .ping:
      var r = TouchPacket(type: .pong)
      r.session = p.session
      r.seq = p.seq
      r.wireSeq = nextSendSeq()  // first: it may draw a new nonce
      r.agentNonce = nonce
      // The display chosen for the receiver's selection, its size and the list version: the echo
      // flag tells the receiver this agent honours the selection and keeps a display list.
      let id = injector.displayID(for: p)
      (r.displayW, r.displayH) = injector.displaySize(id)
      r.chosenDisplay = id
      r.listVersion = registry.version
      r.flags = TouchPacket.targetEcho | (p.flags & TouchPacket.targetBuiltin)
      if paused { r.flags |= TouchPacket.agentPaused }
      if keys != nil { r.flags |= TouchPacket.keyboardCapable }
      if let wire = TouchProtocol.encode(r, key: key) { conn.send(content: wire, completion: .idempotent) }
      let rtt = p.pingRTTms
      receiver = ReceiverInfo(address: Agent.hostText(conn.endpoint), lastPing: DispatchTime.now().uptimeNanoseconds,
                              rttMs: rtt.isFinite && rtt > 0 && rtt < 60_000 ? rtt : 0, display: id,
                              displayW: r.displayW, displayH: r.displayH)
      if knownSessions.insert(p.session).inserted {
        if knownSessions.count > 64 { knownSessions.removeAll() }
        logLine("Receiver connected from \(conn.endpoint) (display \(id), \(r.displayW)x\(r.displayH) pt)")
      }
    case .listRequest:
      guard p.agentNonce == nonce else { return }  // only receivers that saw a Pong of this run
      let list = registry.displays
      let seq = nextSendSeq()
      guard p.agentNonce == nonce,
            let msg = DisplayListMessage.encode(session: p.session, agentNonce: nonce, version: registry.version,
                                                wireSeq: seq, displays: list, key: key)
      else { return }
      conn.send(content: msg, completion: .idempotent)
      if verbose { logLine("Sent display list v\(registry.version) (\(list.count) displays, \(msg.count) bytes)") }
    case .state:
      guard p.agentNonce == nonce else {
        if verbose { logLine("State with an old agent nonce ignored") }
        return
      }
      let verdict = replay.check(session: p.session, seq: p.seq)
      guard verdict != .rejected else {
        if verbose { logLine("Replayed / reordered State seq \(p.seq) ignored") }
        return
      }
      if !paused, injectionAllowed { injector.apply(p) }
      if verdict == .acceptedOverCapacity { renewNonceAfterOverflow() }
    case .key:
      guard let keys = keys, p.agentNonce == nonce else { return }
      let verdict = keyReplay.check(session: p.session, seq: p.seq)
      guard verdict != .rejected else {
        if verbose { logLine("Replayed / reordered Key seq \(p.seq) ignored") }
        return
      }
      // HIToolbox / TIS must only be used on the main thread (KeyInjector checks it).
      if !paused, injectionAllowed { DispatchQueue.main.async { keys.apply(p) } }
      if verdict == .acceptedOverCapacity { renewNonceAfterOverflow() }
    case .pong:
      break
    }
  }

  /// Audit N-3: the replay record forgot a session, so its old packets would be fresh again. A new
  /// nonce makes all of them stale instead; the receiver picks it up from its next Pong.
  private func renewNonceAfterOverflow() {
    injector.releaseAll()
    keys?.releaseAllOnMain()
    renewNonce()
    logLine("Replay record full: new agent nonce (the receiver reconnects within a second)")
  }
}

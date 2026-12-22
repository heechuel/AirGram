import Foundation
import TouchCore

/// What the menu bar shows, most important first (docs/mvp4-phase2-ui-design.md 2.2).
public enum AgentStatus: Equatable {
  /// The UDP listener could not start (port in use by another agent, …).
  case failed(String)
  /// Accessibility permission missing: touches cannot be turned into clicks.
  case needsAccessibility
  /// Paused from the menu (the receiver stays connected and shows the pause).
  case paused(connected: Bool)
  /// A receiver pinged within the last `aliveNs`.
  case connected(ReceiverInfo)
  /// Listening, no receiver yet (or it went silent).
  case waiting

  /// Same liveness rule as the receiver's "응답 없음" (3 s without a Pong).
  public static let aliveNs: UInt64 = 3_000_000_000

  public static func from(_ s: AgentSnapshot, accessibilityTrusted: Bool, now: UInt64) -> AgentStatus {
    if let f = s.failure { return .failed(f) }
    if !accessibilityTrusted { return .needsAccessibility }
    let live = s.receiver.flatMap { now >= $0.lastPing && now - $0.lastPing <= aliveNs ? $0 : nil }
    if s.paused { return .paused(connected: live != nil) }
    if let r = live { return .connected(r) }
    return .waiting
  }

  /// One status line, e.g. "연결됨 · 192.168.0.12 · 4 ms".
  public func title(port: UInt16) -> String {
    switch self {
    case .failed(let text): return "오류: \(text)"
    case .needsAccessibility: return "손쉬운 사용 권한 필요"
    case .paused(let connected): return connected ? "일시정지됨 · 수신기 연결 유지" : "일시정지됨"
    case .connected(let r):
      var t = "연결됨 · \(r.address)"
      if r.rttMs > 0 { t += " · \(Int(r.rttMs.rounded())) ms" }
      return t
    case .waiting: return "대기 중 · UDP \(port)"
    }
  }

  /// SF Symbol for the menu bar icon (template image, follows light / dark menu bar).
  public var symbolName: String {
    switch self {
    case .failed, .needsAccessibility: return "exclamationmark.triangle"
    case .paused: return "pause.circle"
    case .connected: return "hand.tap.fill"
    case .waiting: return "hand.tap"
    }
  }
}

/// Label for a display in the menu: "Built-in Retina Display — 1470×956 pt (2940×1912 px) · 내장 · 메인".
public func menuLabel(_ d: MacDisplay) -> String {
  var s = (d.name.isEmpty ? "디스플레이 \(d.id)" : d.name) + " — \(d.w)×\(d.h) pt"
  if d.pw > 0 && d.ph > 0 { s += " (\(d.pw)×\(d.ph) px)" }
  if d.builtin { s += " · 내장" }
  if d.main { s += " · 메인" }
  if d.mirrors != 0 { s += " · 미러링" }
  return s
}

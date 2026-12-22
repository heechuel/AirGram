import AgentKit
import AppKit
import ApplicationServices
import CryptoKit
import TouchCore

/// The menu bar app: runs the agent (AgentKit) in-process and shows its state, the pairing code
/// and the switches in an NSStatusItem menu (docs/mvp4-phase2-ui-design.md section 2).
final class AppDelegate: NSObject, NSApplicationDelegate, NSMenuDelegate {
  static let defaultBundleID = "local.myairplayreceiver.MacTouchAgent"
  static let accessibilitySettingsURL =
    URL(string: "x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility")!
  /// The 1.1 example LaunchAgent for the command line agent: it would hold the same UDP port.
  static let cliLaunchAgent = FileManager.default.homeDirectoryForCurrentUser
    .appendingPathComponent("Library/LaunchAgents/com.example.mac-touch-agent.plist")

  private let port = TouchProtocol.defaultPort
  private let queue = DispatchQueue(label: "MacTouchAgent.agent")
  private var registry: DisplayRegistry!
  private var injector: Injector!
  private var keyInjector: KeyInjector!  // keyboard (1.4), main thread
  private var agent: Agent!
  private var code = ""
  private var trusted = false

  private var statusItem: NSStatusItem!
  private let menu = NSMenu()
  private var menuOpen = false
  private var timer: Timer?
  private var copiedUntil = Date.distantPast
  // Menu lines refreshed every second while the menu is open.
  private var statusLine: NSMenuItem?
  private var detailLine: NSMenuItem?
  private var codeLine: NSMenuItem?

  private let defaults = UserDefaults.standard
  private var keepCode: Bool {
    get { defaults.bool(forKey: "keepPairingCode") }
    set { defaults.set(newValue, forKey: "keepPairingCode") }
  }

  private lazy var bundleID = Bundle.main.bundleIdentifier ?? AppDelegate.defaultBundleID
  private lazy var loginItem = LoginItem(label: bundleID,
                                         executablePath: Bundle.main.executablePath ?? CommandLine.arguments[0])
  private var version: String {
    Bundle.main.infoDictionary?["CFBundleShortVersionString"] as? String ?? "dev"
  }

  // MARK: - Start / stop

  func applicationDidFinishLaunching(_ notification: Notification) {
    // One copy only: a second one could not listen on the same UDP port anyway.
    let others = NSRunningApplication.runningApplications(withBundleIdentifier: bundleID)
      .filter { $0.processIdentifier != ProcessInfo.processInfo.processIdentifier }
    if !others.isEmpty {
      logLine("MacTouchAgent is already running (pid \(others[0].processIdentifier)); quitting this copy")
      NSApp.terminate(nil)
      return
    }

    code = initialCode()
    registry = DisplayRegistry(queue: queue)
    registry.start(setUpApplication: false)
    injector = Injector(target: .auto, registry: registry, invertScroll: false, verbose: false)
    keyInjector = KeyInjector(verbose: false)
    agent = Agent(key: AppDelegate.key(code), queue: queue, injector: injector, registry: registry, verbose: false,
                  keyInjector: keyInjector)
    agent.onListenerFailure = { [weak self] _ in DispatchQueue.main.async { self?.refresh() } }
    startListening()

    // Ask for Accessibility once (system prompt); afterwards the state is polled every second.
    let prompt = kAXTrustedCheckOptionPrompt.takeUnretainedValue() as String
    trusted = AXIsProcessTrustedWithOptions([prompt: true] as CFDictionary)
    agent.setInjectionAllowed(trusted)

    statusItem = NSStatusBar.system.statusItem(withLength: NSStatusItem.variableLength)
    menu.delegate = self
    menu.autoenablesItems = false
    statusItem.menu = menu
    if loginItem.needsUpdate { try? loginItem.enable() }  // the app was moved: start the new path

    logLine("MacTouchAgent \(version) started (UDP \(port), pairing code \(keepCode ? "kept" : "one-time"))")
    refresh()
    let t = Timer(timeInterval: 1, repeats: true) { [weak self] _ in self?.tick() }
    RunLoop.main.add(t, forMode: .common)  // also while the menu is open
    timer = t
  }

  func applicationWillTerminate(_ notification: Notification) {
    agent?.stop()  // lets go of any held mouse button
  }

  private func startListening() {
    do {
      try agent.start(port: port)
    } catch {
      logLine("Cannot listen on UDP \(port): \(error)")
    }
  }

  private func initialCode() -> String {
    if keepCode, let stored = try? Pairing.loadOrCreate() { return stored.code }
    return Pairing.generate()  // one-time: memory only
  }

  static func key(_ code: String) -> TouchKey {
    TouchProtocol.deriveKey(pairingCode: code)!  // generated codes are never empty
  }

  // MARK: - Status

  private func currentStatus() -> (AgentStatus, AgentSnapshot) {
    let snap = agent.snapshot()
    return (AgentStatus.from(snap, accessibilityTrusted: trusted, now: DispatchTime.now().uptimeNanoseconds), snap)
  }

  private func tick() {
    let now = AXIsProcessTrusted()
    if now != trusted {
      trusted = now
      agent.setInjectionAllowed(now)
      logLine(now ? "Accessibility permission granted" : "Accessibility permission missing")
    }
    refresh()
  }

  /// Menu bar icon and, while the menu is open, its live lines.
  private func refresh() {
    guard let button = statusItem?.button, agent != nil else { return }
    let (status, snap) = currentStatus()
    let image = NSImage(systemSymbolName: status.symbolName, accessibilityDescription: "MacTouchAgent")
    image?.isTemplate = true
    button.image = image
    button.toolTip = "MacTouchAgent — " + status.title(port: port)
    if menuOpen {
      statusLine?.title = status.title(port: port)
      detailLine?.title = detailText(status, snap) ?? ""
      codeLine?.title = codeTitle()
    }
  }

  private func detailText(_ status: AgentStatus, _ snap: AgentSnapshot) -> String? {
    switch status {
    case .connected(let r):
      return "대상 화면: " + displayName(r.display, snap) + " — \(r.displayW)×\(r.displayH) pt"
    case .paused(let connected) where connected:
      if let r = snap.receiver { return "수신기 \(r.address) · 다시 시작하면 바로 조작됩니다" }
      return nil
    case .needsAccessibility:
      return "시스템 설정에서 MacTouchAgent를 켜야 클릭할 수 있습니다"
    case .failed:
      return "다른 mac-touch-agent(터미널·CLI LaunchAgent)가 실행 중인지 확인하세요"
    case .waiting:
      if snap.legacyReceiver != nil { return "Windows 수신기를 2.0으로 업데이트하세요 (구버전 패킷 수신)" }
      return "Windows F1 > 입력 제어에 아래 코드를 입력하세요"
    default:
      return nil
    }
  }

  private func displayName(_ id: UInt32, _ snap: AgentSnapshot) -> String {
    if let d = snap.displays.first(where: { $0.id == id }), !d.name.isEmpty { return "\"\(d.name)\"" }
    return "디스플레이 \(id)"
  }

  private func codeTitle() -> String {
    Date() < copiedUntil ? "페어링 코드: \(code)   ✓ 복사됨" : "페어링 코드: \(code)"
  }

  // MARK: - Menu

  func menuWillOpen(_ menu: NSMenu) { menuOpen = true }
  func menuDidClose(_ menu: NSMenu) { menuOpen = false }

  func menuNeedsUpdate(_ menu: NSMenu) {
    guard agent != nil else { return }
    let (status, snap) = currentStatus()
    menu.removeAllItems()

    let s = item(status.title(port: port))
    s.isEnabled = false
    statusLine = s
    menu.addItem(s)
    let d = item(detailText(status, snap) ?? "")
    d.isEnabled = false
    detailLine = d
    menu.addItem(d)
    if case .failed = status { menu.addItem(item("다시 시도", #selector(retryListening))) }
    menu.addItem(.separator())

    let c = item(codeTitle(), #selector(copyCode))
    c.toolTip = "클릭하면 클립보드에 복사합니다"
    codeLine = c
    menu.addItem(c)
    menu.addItem(item("새 페어링 코드 발급…", #selector(rotateCode)))
    let keep = item("재시작해도 코드 유지", #selector(toggleKeepCode))
    keep.state = keepCode ? .on : .off
    keep.toolTip = "켜면 코드를 ~/Library/Application Support/mac-touch-agent/pairing-code(0600)에 저장합니다"
    menu.addItem(keep)
    menu.addItem(.separator())

    let pause = item("터치·키보드 제어 일시정지", #selector(togglePause), key: "p")
    pause.toolTip = "켜면 Windows에서 오는 터치·펜과 키보드 입력을 무시하고, 눌린 버튼과 키를 바로 놓습니다"
    pause.state = snap.paused ? .on : .off
    menu.addItem(pause)
    menu.addItem(displaysItem(snap))
    menu.addItem(.separator())

    if trusted {
      let ax = item("손쉬운 사용 권한: 허용됨")
      ax.state = .on
      ax.isEnabled = false
      menu.addItem(ax)
    } else {
      menu.addItem(item("손쉬운 사용 권한 허용하기… (시스템 설정 열기)", #selector(openAccessibilitySettings)))
    }
    let login = item("로그인 시 자동 실행", #selector(toggleLoginItem))
    login.state = loginItem.isEnabled ? .on : .off
    menu.addItem(login)
    if FileManager.default.fileExists(atPath: AppDelegate.cliLaunchAgent.path) {
      let w = item("⚠ CLI LaunchAgent(com.example.mac-touch-agent)도 등록돼 있습니다")
      w.toolTip = "같은 UDP 포트를 씁니다. launchctl bootout 후 plist를 지우세요 (README 참고)."
      w.isEnabled = false
      menu.addItem(w)
    }
    menu.addItem(.separator())
    menu.addItem(item("MacTouchAgent \(version) 정보", #selector(showAbout)))
    menu.addItem(item("종료", #selector(quit), key: "q"))
  }

  private func displaysItem(_ snap: AgentSnapshot) -> NSMenuItem {
    let top = NSMenuItem(title: "디스플레이 (\(snap.displays.count))", action: nil, keyEquivalent: "")
    let sub = NSMenu()
    sub.autoenablesItems = false
    let current = snap.receiver?.display
    for d in snap.displays {
      let i = NSMenuItem(title: menuLabel(d), action: nil, keyEquivalent: "")
      i.state = d.id == current ? .on : .off
      i.isEnabled = false
      sub.addItem(i)
    }
    if snap.displays.isEmpty {
      let i = NSMenuItem(title: "감지된 디스플레이 없음", action: nil, keyEquivalent: "")
      i.isEnabled = false
      sub.addItem(i)
    }
    sub.addItem(.separator())
    let note = NSMenuItem(title: "터치 대상은 Windows F1 > 입력 제어 > 터치 대상에서 고릅니다", action: nil, keyEquivalent: "")
    note.isEnabled = false
    sub.addItem(note)
    top.submenu = sub
    return top
  }

  private func item(_ title: String, _ action: Selector? = nil, key: String = "") -> NSMenuItem {
    let i = NSMenuItem(title: title, action: action, keyEquivalent: key)
    i.target = self
    return i
  }

  // MARK: - Actions

  @objc private func copyCode() {
    NSPasteboard.general.clearContents()
    NSPasteboard.general.setString(code, forType: .string)
    copiedUntil = Date().addingTimeInterval(2)
    refresh()
  }

  @objc private func rotateCode() {
    NSApp.activate(ignoringOtherApps: true)
    let alert = NSAlert()
    alert.messageText = "새 페어링 코드를 발급할까요?"
    alert.informativeText = "지금 코드는 즉시 무효가 됩니다. 연결된 Windows에서 F1 > 입력 제어 > 페어링 코드에 "
      + "새 코드를 다시 입력해야 터치·펜·키보드 제어가 이어집니다. 새 코드는 클립보드에도 복사됩니다."
    alert.addButton(withTitle: "새 코드 발급")
    alert.addButton(withTitle: "취소")
    guard alert.runModal() == .alertFirstButtonReturn else { return }
    let fresh = Pairing.generate()
    if keepCode {
      do {
        try Pairing.save(fresh)
      } catch {
        showError("코드를 저장하지 못했습니다", error)
        return
      }
    }
    agent.rekey(AppDelegate.key(fresh))
    code = fresh
    copyCode()
  }

  @objc private func toggleKeepCode() {
    do {
      if keepCode {
        try Pairing.forget()
        keepCode = false
      } else {
        try Pairing.save(code)  // the code in use now becomes the kept one
        keepCode = true
      }
    } catch {
      showError("코드 저장 설정을 바꾸지 못했습니다", error)
    }
  }

  @objc private func togglePause() {
    agent.setPaused(!agent.snapshot().paused)
    refresh()
  }

  @objc private func openAccessibilitySettings() {
    let prompt = kAXTrustedCheckOptionPrompt.takeUnretainedValue() as String
    _ = AXIsProcessTrustedWithOptions([prompt: true] as CFDictionary)
    NSWorkspace.shared.open(AppDelegate.accessibilitySettingsURL)
  }

  @objc private func toggleLoginItem() {
    do {
      if loginItem.isEnabled { try loginItem.disable() } else { try loginItem.enable() }
    } catch {
      showError("로그인 시 자동 실행을 바꾸지 못했습니다", error)
    }
  }

  @objc private func retryListening() {
    agent.stop()
    startListening()
  }

  @objc private func showAbout() {
    NSApp.activate(ignoringOtherApps: true)
    NSApp.orderFrontStandardAboutPanel(options: [
      .applicationName: "MacTouchAgent",
      .applicationVersion: version,
      .credits: NSAttributedString(string: "my-airplay-receiver(Windows)의 터치·펜 입력을 이 Mac의 마우스 입력으로,\n"
        + "키보드 입력(F1 > 입력 제어, Ctrl+Alt+K)을 이 Mac의 키 입력으로 바꿉니다.\n"
        + "UDP \(port) · 페어링 코드는 \(keepCode ? "저장된 코드" : "1회용(메모리에만 보관)")"),
    ])
  }

  @objc private func quit() {
    NSApp.terminate(nil)
  }

  private func showError(_ title: String, _ error: Error) {
    NSApp.activate(ignoringOtherApps: true)
    let alert = NSAlert()
    alert.alertStyle = .warning
    alert.messageText = title
    alert.informativeText = "\(error.localizedDescription)"
    alert.runModal()
  }
}

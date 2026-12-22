import ApplicationServices
import Foundation
import TouchCore

/// The command line agent (`mac-touch-agent [options]`, or `MacTouchAgent --cli [options]`).
/// Options and output are the same as in 1.1.
public enum CommandLineAgent {
  static let usage = """
    mac-touch-agent: control this Mac with touch / pen from my-airplay-receiver (Windows).

    Usage: mac-touch-agent [options]
           MacTouchAgent.app/Contents/MacOS/MacTouchAgent --cli [options]
      --port <n>          UDP port (default 47800, must match the receiver's F1 > 입력 제어 setting)
      --display auto|main|<id>
                          display the touches land on. auto (default) follows the receiver's
                          F1 > 입력 제어 > 터치 대상 (any connected display, or "자동": the AirPlay
                          display); main or <id> fixes one display
      --list-displays     list connected displays (ID, name, size, flags) and exit
      --invert-scroll     reverse two-finger scrolling
      --verbose           log every button change and rejected packet
      -h, --help          this help

    Pairing code (enter it on Windows: F1 > 입력 제어 > 페어링 코드):
      (default)           a new one-time code on every start, kept in memory only, never written
                          to disk: a code seen once is useless after the agent stops
      --persist           keep one code across restarts (home use): stored in
                          ~/Library/Application Support/mac-touch-agent/pairing-code (mode 0600),
                          created on first use
      --rotate-token      replace the stored code now (old one stops working), then run like
                          --persist. --new-code is the same
      --forget-token      delete the stored code and exit (back to one-time codes)
      --show-code         print the stored code and exit
    """

  struct Options {
    var port: UInt16 = TouchProtocol.defaultPort
    var display = DisplayTarget.auto
    var listDisplays = false
    var showCode = false
    var forgetCode = false
    var pairing = PairingMode.oneTime
    var invertScroll = false
    var verbose = false
  }

  static func fail(_ message: String) -> Never {
    FileHandle.standardError.write(Data("error: \(message)\n\n\(usage)\n".utf8))
    exit(2)
  }

  static func parseOptions(_ arguments: [String]) -> Options {
    var o = Options()
    var args = arguments.makeIterator()
    while let a = args.next() {
      switch a {
      case "--port":
        guard let v = args.next(), let p = UInt16(v), p >= 1024 else { fail("--port needs a number 1024-65535") }
        o.port = p
      case "--display":
        guard let v = args.next(), let d = DisplayTarget(v) else { fail("--display needs auto, main or a display ID") }
        o.display = d
      case "--list-displays": o.listDisplays = true
      case "--show-code": o.showCode = true
      case "--forget-token", "--forget-code": o.forgetCode = true
      case "--persist": if o.pairing == .oneTime { o.pairing = .persist }
      case "--rotate-token", "--new-code": o.pairing = .rotate
      case "--invert-scroll": o.invertScroll = true
      case "--verbose", "-v": o.verbose = true
      case "-h", "--help":
        print(usage)
        exit(0)
      default: fail("unknown option \(a)")
      }
    }
    return o
  }

  static func printCode(_ code: String, created: Bool, stored: Bool) {
    let note = stored ? (created ? "   (new, stored)" : "   (stored)") : "   (one-time, this run only)"
    print("""

      ┌──────────────────────────────────────────────┐
        Pairing code: \(code)\(note)
        Windows: F1 > 입력 제어 > 페어링 코드
      └──────────────────────────────────────────────┘

      """)
  }

  /// Accessibility permission is required to post mouse events. Asks once (system prompt), then
  /// waits until it is granted.
  static func ensureAccessibility() {
    let prompt = kAXTrustedCheckOptionPrompt.takeUnretainedValue() as String
    if AXIsProcessTrustedWithOptions([prompt: true] as CFDictionary) { return }
    logLine("""
      Accessibility permission is needed to move the pointer and click.
        System Settings > Privacy & Security > Accessibility: turn on the app that runs this agent
        (Terminal / iTerm when started from a shell, MacTouchAgent for --cli inside the app, or the
        mac-touch-agent binary for a LaunchAgent).
      Waiting for the permission... (if clicks still do nothing afterwards, restart the agent)
      """)
    while !AXIsProcessTrusted() { Thread.sleep(forTimeInterval: 1) }
    logLine("Accessibility permission granted")
  }

  // Kept alive for the life of the process.
  static var signalSources: [DispatchSourceSignal] = []

  public static func run(arguments: [String]) -> Never {
    let options = parseOptions(arguments)

    if options.listDisplays {
      Displays.printList()
      exit(0)
    }

    if options.forgetCode {
      do {
        let existed = try Pairing.forget()
        print(existed ? "Stored pairing code deleted (\(Pairing.defaultURL.path)). The agent now makes a one-time code on every start."
                      : "No stored pairing code (\(Pairing.defaultURL.path)).")
        exit(0)
      } catch {
        fail("cannot delete \(Pairing.defaultURL.path): \(error)")
      }
    }

    if options.showCode {
      guard let code = Pairing.load() else {
        print("No stored pairing code. Without --persist the agent shows a new one-time code when it starts.")
        exit(1)
      }
      printCode(code, created: false, stored: true)
      exit(0)
    }

    let pairing: (code: String, created: Bool, stored: Bool)
    do {
      pairing = try Pairing.code(for: options.pairing)
    } catch {
      fail("cannot read or write the pairing code: \(error)")
    }
    guard let key = TouchProtocol.deriveKey(pairingCode: pairing.code) else { fail("invalid pairing code") }
    if !pairing.stored && Pairing.isStored() {
      logLine("""
        Note: a stored pairing code exists (\(Pairing.defaultURL.path)) but is not used in one-time mode.
          Remove it with --forget-token, or use it with --persist.
        """)
    }

    if case .id(let id) = options.display, !Displays.active().contains(id) {
      fail("display \(id) is not active. Run --list-displays to see the IDs.")
    }

    ensureAccessibility()
    if pairing.stored && !pairing.created {
      // Audit N-1: a LaunchAgent runs with --persist and its output goes to a log file, which
      // should not hold the long-lived code. A new or rotated code is still shown once.
      logLine("Using the stored pairing code (print it with: mac-touch-agent --show-code)")
    } else {
      printCode(pairing.code, created: pairing.created, stored: pairing.stored)
    }
    let queue = DispatchQueue(label: "mac-touch-agent")
    let registry = DisplayRegistry(queue: queue)
    registry.start()
    let injector = Injector(target: options.display, registry: registry, invertScroll: options.invertScroll,
                            verbose: options.verbose)
    let keyInjector = KeyInjector(verbose: options.verbose)  // main thread (this one)
    let agent = Agent(key: key, queue: queue, injector: injector, registry: registry, verbose: options.verbose,
                      keyInjector: keyInjector)
    agent.onListenerFailure = { _ in exit(1) }
    do {
      try agent.start(port: options.port)
    } catch {
      fail("cannot listen on UDP \(options.port): \(error)")
    }
    logLine("Target display: \(options.display)")
    for d in Displays.snapshot() { logLine("  \(Displays.label(d))") }

    // Ctrl+C / kill: release any held button and key before quitting. Handled on the main queue:
    // keys are released there (KeyInjector), buttons on the agent queue (Agent.stop).
    for sig in [SIGINT, SIGTERM] {
      signal(sig, SIG_IGN)
      let s = DispatchSource.makeSignalSource(signal: sig, queue: .main)
      s.setEventHandler {
        agent.stop()
        keyInjector.releaseAll()
        logLine("Stopped")
        exit(0)
      }
      s.resume()
      signalSources.append(s)
    }

    // The main run loop (not dispatchMain()): NSScreen and the display reconfiguration callback
    // need it to see displays come and go; the main queue is serviced by it as well.
    withExtendedLifetime((agent, registry, keyInjector)) {
      RunLoop.main.run()
    }
    exit(0)
  }
}

// swift-tools-version:5.7
// mac-touch-agent: receives touch / pen gestures from my-airplay-receiver (Windows) over UDP and
// turns them into mouse events on this Mac. No third-party dependencies.
//
//   MacTouchAgent   menu bar app (AppKit, LSUIElement), bundled by ./build-app.sh
//   mac-touch-agent command line agent (same engine; the app also runs it with --cli)
import PackageDescription

let package = Package(
  name: "mac-touch-agent",
  platforms: [.macOS(.v12)],
  products: [
    .executable(name: "mac-touch-agent", targets: ["mac-touch-agent"]),
    .executable(name: "MacTouchAgent", targets: ["MacTouchAgent"]),
  ],
  targets: [
    // Wire format, signing, pairing code and the replay / address checks (unit tested).
    .target(name: "TouchCore"),
    // The agent engine shared by the app and the CLI: UDP listener, CGEvent injection, display
    // registry, command line mode, agent status and the login item (LaunchAgent).
    .target(name: "AgentKit", dependencies: ["TouchCore"]),
    // Command line agent: a thin wrapper around AgentKit.CommandLineAgent.
    .executableTarget(name: "mac-touch-agent", dependencies: ["AgentKit"]),
    // Menu bar app.
    .executableTarget(name: "MacTouchAgent", dependencies: ["AgentKit", "TouchCore"]),
    .testTarget(name: "TouchCoreTests", dependencies: ["TouchCore"]),
    .testTarget(name: "AgentKitTests", dependencies: ["AgentKit", "TouchCore"]),
  ]
)

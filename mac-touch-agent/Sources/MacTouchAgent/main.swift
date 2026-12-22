import AgentKit
import AppKit

// MacTouchAgent: menu bar app (LSUIElement, no Dock icon, no window).
//   MacTouchAgent --cli [options]   runs the command line agent instead (same options as
//                                   mac-touch-agent; see `--cli --help`).
let arguments = Array(CommandLine.arguments.dropFirst())
if let i = arguments.firstIndex(of: "--cli") {
  var rest = arguments
  rest.remove(at: i)
  CommandLineAgent.run(arguments: rest)
}

let app = NSApplication.shared
let delegate = AppDelegate()
app.delegate = delegate
app.setActivationPolicy(.accessory)
app.run()

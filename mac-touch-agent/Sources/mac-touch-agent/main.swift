import AgentKit

// Command line agent. Everything lives in AgentKit so the menu bar app can run the same mode
// with `MacTouchAgent.app/Contents/MacOS/MacTouchAgent --cli [options]`.
CommandLineAgent.run(arguments: Array(CommandLine.arguments.dropFirst()))

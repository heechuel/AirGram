#pragma once
#include <functional>
#include <string>

#include <spdlog/spdlog.h>

namespace mar {

// Receives every formatted log line (UTF-8). Called from arbitrary threads.
using LogLineCallback = std::function<void(const std::string& line)>;

// Sets up the default logger: rotating file under %LOCALAPPDATA%\my-airplay-receiver\logs,
// the debugger output, and an optional callback (the UI log view).
void InitLogging(LogLineCallback ui_callback);

std::wstring LogDirectory();

}  // namespace mar

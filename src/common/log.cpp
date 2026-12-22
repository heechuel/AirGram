#include "common/log.h"

#include <windows.h>
#include <shlobj.h>

#include <chrono>
#include <ctime>
#include <filesystem>
#include <memory>
#include <vector>

#include <spdlog/sinks/callback_sink.h>
#include <spdlog/sinks/msvc_sink.h>
#include <spdlog/sinks/basic_file_sink.h>

#include <algorithm>

#include "common/strings.h"

namespace mar {

std::wstring LogDirectory() {
  PWSTR base = nullptr;
  std::wstring dir;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &base))) {
    dir = std::wstring(base) + L"\\my-airplay-receiver\\logs";
  }
  CoTaskMemFree(base);
  return dir;
}

void InitLogging(LogLineCallback ui_callback) {
  std::vector<spdlog::sink_ptr> sinks;

  // One file per run: app-YYYYMMDD-HHMMSS-<pid>.log. A shared rotating app.log broke when two
  // instances (or a test run) had it open: the rename during rotation fails on Windows and that
  // process silently stops logging. The newest kKeepLogs run files are kept.
  const std::wstring dir = LogDirectory();
  if (!dir.empty()) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::create_directories(dir, ec);
    constexpr std::size_t kKeepLogs = 15;
    std::vector<fs::path> old;
    for (const auto& e : fs::directory_iterator(dir, ec)) {
      const auto name = e.path().filename().wstring();
      if (name.rfind(L"app-", 0) == 0 && e.path().extension() == L".log") old.push_back(e.path());
    }
    std::sort(old.begin(), old.end());  // names sort chronologically
    while (old.size() >= kKeepLogs) {
      fs::remove(old.front(), ec);
      old.erase(old.begin());
    }
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t name[96];
    swprintf_s(name, L"\\app-%04u%02u%02u-%02u%02u%02u-%lu.log", st.wYear, st.wMonth, st.wDay, st.wHour,
               st.wMinute, st.wSecond, GetCurrentProcessId());
    try {
      sinks.push_back(std::make_shared<spdlog::sinks::basic_file_sink_mt>(WideToUtf8(dir + name), false));
    } catch (const spdlog::spdlog_ex& e) {
      OutputDebugStringA(e.what());
    }
  }
  sinks.push_back(std::make_shared<spdlog::sinks::msvc_sink_mt>());

  if (ui_callback) {
    auto cb = std::make_shared<spdlog::sinks::callback_sink_mt>(
        [ui_callback](const spdlog::details::log_msg& msg) {
          const std::time_t t = std::chrono::system_clock::to_time_t(msg.time);
          std::tm tm{};
          localtime_s(&tm, &t);
          char hms[16];
          std::strftime(hms, sizeof(hms), "%H:%M:%S", &tm);
          std::string line = fmt::format("{} [{}] {}", hms,
                                         spdlog::level::to_string_view(msg.level),
                                         std::string_view(msg.payload.data(), msg.payload.size()));
          ui_callback(line);
        });
    sinks.push_back(cb);
  }

  auto logger = std::make_shared<spdlog::logger>("mar", sinks.begin(), sinks.end());
  logger->set_pattern("%Y-%m-%d %H:%M:%S.%e [%l] [t%t] %v");
  logger->set_level(spdlog::level::debug);
  logger->flush_on(spdlog::level::info);
  logger->set_error_handler([](const std::string& msg) {
    OutputDebugStringA(("[log error] " + msg + "\n").c_str());
  });
  spdlog::set_default_logger(logger);
}

}  // namespace mar

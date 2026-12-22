// Smoke test: the UxPlay protocol library built with MSVC links, initializes, creates a pairing
// identity and hands its public key to the dnssd shim. No sockets are opened.
#include <winsock2.h>
#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>

extern "C" {
#include "raop.h"
#include "dnssd_shim.h"
}

#include <dbghelp.h>
#pragma comment(lib, "dbghelp.lib")

namespace {
LONG WINAPI CrashFilter(EXCEPTION_POINTERS* ep) {
  HANDLE proc = GetCurrentProcess();
  SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME);
  SymInitialize(proc, nullptr, TRUE);
  CONTEXT ctx = *ep->ContextRecord;
  STACKFRAME64 f{};
  f.AddrPC.Offset = ctx.Rip;
  f.AddrPC.Mode = AddrModeFlat;
  f.AddrFrame.Offset = ctx.Rbp;
  f.AddrFrame.Mode = AddrModeFlat;
  f.AddrStack.Offset = ctx.Rsp;
  f.AddrStack.Mode = AddrModeFlat;
  std::fprintf(stderr, "CRASH code=0x%08lX\n", ep->ExceptionRecord->ExceptionCode);
  for (int i = 0; i < 20 && StackWalk64(IMAGE_FILE_MACHINE_AMD64, proc, GetCurrentThread(), &f, &ctx,
                                        nullptr, SymFunctionTableAccess64, SymGetModuleBase64, nullptr);
       ++i) {
    char buf[sizeof(SYMBOL_INFO) + 256]{};
    auto* sym = reinterpret_cast<SYMBOL_INFO*>(buf);
    sym->SizeOfStruct = sizeof(SYMBOL_INFO);
    sym->MaxNameLen = 255;
    DWORD64 disp = 0;
    IMAGEHLP_LINE64 line{};
    line.SizeOfStruct = sizeof(line);
    DWORD ldisp = 0;
    const bool has_sym = SymFromAddr(proc, f.AddrPC.Offset, &disp, sym);
    const bool has_line = SymGetLineFromAddr64(proc, f.AddrPC.Offset, &ldisp, &line);
    std::fprintf(stderr, "  #%d %s %s:%lu\n", i, has_sym ? sym->Name : "?",
                 has_line ? line.FileName : "?", has_line ? line.LineNumber : 0);
  }
  std::fflush(stderr);
  return EXCEPTION_EXECUTE_HANDLER;
}

void Noop(void*) {}
void AudioNoop(void*, raop_ntp_t*, audio_decode_struct*) {}
void VideoNoop(void*, raop_ntp_t*, video_decode_struct*) {}
int CodecNoop(void*, video_codec_t) { return 0; }
}  // namespace

int main() {
  SetUnhandledExceptionFilter(CrashFilter);
  WSADATA wsa{};
  WSAStartup(MAKEWORD(2, 2), &wsa);
  int failures = 0;
  auto check = [&](bool c, const char* what) {
    if (!c) {
      std::fprintf(stderr, "FAIL: %s\n", what);
      ++failures;
    }
  };

  const unsigned char hw[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
  int err = 0;
  dnssd_t* dnssd = dnssd_init("test", 4, reinterpret_cast<const char*>(hw), 6, &err, 0);
  check(dnssd != nullptr && err == 0, "dnssd_init");
  check(dnssd_get_airplay_features(dnssd) == 0x5A7FFEE6ull, "default features");
  dnssd_set_airplay_features(dnssd, 42, 1);
  check((dnssd_get_airplay_features(dnssd) >> 42) & 1, "feature bit 42");

  raop_callbacks_t cbs{};
  cbs.audio_process = AudioNoop;
  cbs.video_process = VideoNoop;
  cbs.video_set_codec = CodecNoop;
  cbs.conn_init = Noop;
  cbs.conn_destroy = Noop;
  raop_t* raop = raop_init(&cbs);
  check(raop != nullptr, "raop_init");

  const auto key = std::filesystem::temp_directory_path() / "mar_uxplay_link_test.pem";
  std::filesystem::remove(key);
  check(raop && raop_init2(raop, 1, "02:11:22:33:44:55", key.string().c_str()) == 0, "raop_init2");
  if (raop) raop_set_dnssd(raop, dnssd);
  const char* pk = mar_dnssd_get_pk(dnssd);
  check(pk && std::strlen(pk) == 64, "pk is 64 hex chars");
  check(std::filesystem::exists(key), "pairing key persisted");

  const char txt[] = "\x05" "a=bcd";
  check(mar_dnssd_set_txt(dnssd, txt, 6, txt, 6) == 0, "set txt");
  int len = 0;
  check(dnssd_get_airplay_txt(dnssd, &len) && len == 6, "get txt");

  // raop_destroy -> httpd_stop locks httpd's never-initialized run_mutex (regression check for
  // the MUTEX_LOCK shim in third_party/compat/posix_compat.h).
  if (raop) raop_destroy(raop);
  dnssd_destroy(dnssd);
  std::filesystem::remove(key);
  if (!failures) std::puts("uxplay_link_test: all checks passed");
  return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}

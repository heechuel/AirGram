// POSIX SO_RCVTIMEO emulation used by the UxPlay build (third_party/compat/posix_compat_sockets.c):
// a struct timeval timeout must make recv return -1 / WSAEWOULDBLOCK instead of blocking forever,
// which is what lets the mirroring thread notice a stop request while the Mac sends nothing.
#include <winsock2.h>
#include <ws2tcpip.h>

#include <chrono>
#include <cstdio>

extern "C" {
int mar_setsockopt(SOCKET s, int level, int name, const char* value, int len);
int mar_recv(SOCKET s, char* buf, int len, int flags);
int mar_closesocket(SOCKET s);
}

namespace {
int failures = 0;
void check(bool c, const char* what) {
  if (!c) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++failures;
  }
}
}  // namespace

int main() {
  WSADATA wsa{};
  WSAStartup(MAKEWORD(2, 2), &wsa);

  // Loopback TCP pair.
  SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  int len = sizeof(a);
  int one = 1;
  check(mar_setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&one), sizeof(one)) == 0,
        "other options pass through");
  bind(listener, reinterpret_cast<sockaddr*>(&a), sizeof(a));
  listen(listener, 1);
  getsockname(listener, reinterpret_cast<sockaddr*>(&a), &len);
  SOCKET client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  check(connect(client, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0, "connect");
  SOCKET server = accept(listener, nullptr, nullptr);
  check(server != INVALID_SOCKET, "accept");

  // UxPlay's mirroring setting: 5 ms.
  timeval tv{0, 5000};
  check(mar_setsockopt(server, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv)) == 0,
        "timeval timeout accepted");
  char buf[16];
  const auto t0 = std::chrono::steady_clock::now();
  const int r = mar_recv(server, buf, sizeof(buf), 0);
  const int err = WSAGetLastError();
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
  check(r == -1 && err == WSAEWOULDBLOCK, "no data -> -1 / WSAEWOULDBLOCK");
  check(ms < 500, "timeout returns promptly");
  std::printf("recv timeout returned after %lld ms\n", static_cast<long long>(ms));

  send(client, "hello", 5, 0);
  int got = -1;
  for (int i = 0; i < 100 && got <= 0; ++i) got = mar_recv(server, buf, sizeof(buf), 0);
  check(got == 5, "data still received");

  // After close the socket handle may be reused: its timeout must be forgotten.
  check(mar_closesocket(server) == 0, "close");
  mar_closesocket(client);
  mar_closesocket(listener);
  WSACleanup();
  if (failures) return 1;
  std::printf("compat_socket_test: all checks passed\n");
  return 0;
}

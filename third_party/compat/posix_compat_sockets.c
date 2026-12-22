/* POSIX-style SO_RCVTIMEO for UxPlay on Winsock; see the comment in posix_compat.h.
 * This file is compiled with posix_compat.h force-included, so the macros are undone first. */
#undef setsockopt
#undef recv
#undef closesocket

#define MAR_MAX_TIMEOUT_SOCKETS 64

static SRWLOCK g_lock = SRWLOCK_INIT;
static struct {
  SOCKET s;
  DWORD ms;
} g_timeouts[MAR_MAX_TIMEOUT_SOCKETS];
static int g_count = 0;

static int find_locked(SOCKET s) {
  for (int i = 0; i < g_count; ++i)
    if (g_timeouts[i].s == s) return i;
  return -1;
}

static void remove_locked(int i) {
  g_timeouts[i] = g_timeouts[g_count - 1];
  --g_count;
}

int mar_setsockopt(SOCKET s, int level, int name, const char* value, int len) {
  if (level == SOL_SOCKET && name == SO_RCVTIMEO && value && len == (int)sizeof(struct timeval)) {
    const struct timeval* tv = (const struct timeval*)value;
    const DWORD ms = (DWORD)(tv->tv_sec * 1000 + (tv->tv_usec + 999) / 1000);
    int stored = 0;
    AcquireSRWLockExclusive(&g_lock);
    int i = find_locked(s);
    if (ms == 0) {
      if (i >= 0) remove_locked(i);
      stored = 1;
    } else if (i >= 0) {
      g_timeouts[i].ms = ms;
      stored = 1;
    } else if (g_count < MAR_MAX_TIMEOUT_SOCKETS) {
      g_timeouts[g_count].s = s;
      g_timeouts[g_count].ms = ms;
      ++g_count;
      stored = 1;
    }
    ReleaseSRWLockExclusive(&g_lock);
    if (stored) return 0;
    /* Table full: fall back to a native timeout in the unit Winsock expects. */
    return setsockopt(s, level, name, (const char*)&ms, (int)sizeof(ms));
  }
  return setsockopt(s, level, name, value, len);
}

int mar_recv(SOCKET s, char* buf, int len, int flags) {
  DWORD ms = 0;
  AcquireSRWLockShared(&g_lock);
  int i = find_locked(s);
  if (i >= 0) ms = g_timeouts[i].ms;
  ReleaseSRWLockShared(&g_lock);
  if (ms) {
    fd_set rd;
    FD_ZERO(&rd);
    FD_SET(s, &rd);
    struct timeval tv;
    tv.tv_sec = (long)(ms / 1000);
    tv.tv_usec = (long)((ms % 1000) * 1000);
    const int ready = select(0, &rd, NULL, NULL, &tv);
    if (ready == 0) {
      WSASetLastError(WSAEWOULDBLOCK);
      return -1;
    }
    if (ready == SOCKET_ERROR) return -1;
  }
  return recv(s, buf, len, flags);
}

int mar_closesocket(SOCKET s) {
  AcquireSRWLockExclusive(&g_lock);
  int i = find_locked(s);
  if (i >= 0) remove_locked(i);
  ReleaseSRWLockExclusive(&g_lock);
  return closesocket(s);
}

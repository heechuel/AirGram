/*
 * POSIX compatibility layer for building third_party/uxplay/lib with MSVC.
 * Force-included (/FI) into every UxPlay C source,
 * so the UxPlay sources themselves stay unmodified.
 */
#ifndef MAR_POSIX_COMPAT_H
#define MAR_POSIX_COMPAT_H

#ifndef WIN32
#define WIN32 1
#endif
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS 1
#endif
#ifndef _WINSOCK_DEPRECATED_NO_WARNINGS
#define _WINSOCK_DEPRECATED_NO_WARNINGS 1
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifndef _SSIZE_T_DEFINED
#define _SSIZE_T_DEFINED
typedef intptr_t ssize_t;
#endif

#ifndef strcasecmp
#define strcasecmp _stricmp
#endif
#ifndef strncasecmp
#define strncasecmp _strnicmp
#endif

#ifndef CLOCK_REALTIME
#define CLOCK_REALTIME 0
#endif
#ifndef CLOCK_MONOTONIC
#define CLOCK_MONOTONIC 1
#endif

/* clock_gettime: REALTIME from the precise system clock, MONOTONIC from QPC. */
static __inline int mar_clock_gettime(int clk, struct timespec* ts) {
  if (clk == CLOCK_MONOTONIC) {
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    ts->tv_sec = (time_t)(c.QuadPart / f.QuadPart);
    ts->tv_nsec = (long)(((c.QuadPart % f.QuadPart) * 1000000000LL) / f.QuadPart);
    return 0;
  } else {
    FILETIME ft;
    ULARGE_INTEGER u;
    GetSystemTimePreciseAsFileTime(&ft);
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    /* 100 ns ticks since 1601-01-01 -> since 1970-01-01 */
    u.QuadPart -= 116444736000000000ULL;
    ts->tv_sec = (time_t)(u.QuadPart / 10000000ULL);
    ts->tv_nsec = (long)((u.QuadPart % 10000000ULL) * 100);
    return 0;
  }
}
#define clock_gettime(clk, ts) mar_clock_gettime((clk), (ts))

static __inline int mar_usleep(unsigned long long usec) {
  DWORD ms = (DWORD)(usec / 1000);
  Sleep(ms ? ms : (usec ? 1 : 0));
  return 0;
}
#define usleep(us) mar_usleep((unsigned long long)(us))

static __inline char* mar_strndup(const char* s, size_t n) {
  size_t len = strnlen(s, n);
  char* p = (char*)malloc(len + 1);
  if (p) {
    memcpy(p, s, len);
    p[len] = '\0';
  }
  return p;
}
#define strndup mar_strndup

/* Linux socket option names. */
#include <mstcpip.h>
#ifndef SOL_TCP
#define SOL_TCP IPPROTO_TCP
#endif
#if !defined(TCP_KEEPIDLE) && defined(TCP_KEEPALIVE)
#define TCP_KEEPIDLE TCP_KEEPALIVE
#endif

/* POSIX receive timeouts. UxPlay sets SO_RCVTIMEO with a struct timeval (5 ms on the mirroring
 * stream socket) and treats EAGAIN/EWOULDBLOCK as "no data yet, check whether to stop". Winsock
 * expects a DWORD in milliseconds and reads tv_sec (0) as "no timeout", so on Windows the
 * mirroring thread blocked in recv until the sender sent more data or closed the connection:
 * stopping the server (quit, restart, sleep) then hung for as long as the Mac stayed silent.
 * The wrappers in posix_compat_sockets.c keep a timeval timeout per socket and make recv return
 * -1 / WSAEWOULDBLOCK when it expires, which is the behaviour UxPlay is written for. Other
 * options, and sockets without such a timeout, go straight to Winsock. */
int mar_setsockopt(SOCKET s, int level, int name, const char* value, int len);
int mar_recv(SOCKET s, char* buf, int len, int flags);
int mar_closesocket(SOCKET s);
#define setsockopt mar_setsockopt
#define recv mar_recv
#define closesocket mar_closesocket

/* UxPlay lib/compat.h maps snprintf to _snprintf, which the UCRT rejects (and which does not
 * NUL-terminate). Include stdio.h first and pin snprintf to the standard function so that
 * compat.h's "#ifndef snprintf" mapping is skipped. */
#include <stdio.h>
#ifndef snprintf
#define snprintf snprintf
#endif

/* Replacement for UxPlay lib/threads.h. With pthreads4w, pthread_t is a struct, so the
 * original "handle = 0" on a failed pthread_create does not compile. Defining THREADS_H here
 * turns the original header into a no-op (it is include-guarded on THREADS_H). */
#ifndef THREADS_H
#define THREADS_H
#include <pthread.h>
#define sleepms(x) usleep((x)*1000)
typedef pthread_t thread_handle_t;
#define THREAD_RETVAL void *
#define THREAD_CREATE(handle, func, arg) \
  if (pthread_create(&(handle), NULL, func, arg)) memset(&(handle), 0, sizeof(handle))
#define THREAD_JOIN(handle) pthread_join(handle, NULL)
typedef pthread_mutex_t mutex_handle_t;
typedef pthread_cond_t cond_handle_t;
#define MUTEX_CREATE(handle) pthread_mutex_init(&(handle), NULL)
/* httpd.c never calls MUTEX_CREATE on its calloc'ed run_mutex: on glibc an all-zero mutex is a
 * valid PTHREAD_MUTEX_INITIALIZER, on pthreads4w it is an invalid NULL pointer. Promote a zero
 * handle to pthreads4w's static initializer (auto-initialized on first lock). httpd's first lock
 * happens in httpd_start on the caller's thread, before its worker thread exists. */
#define MUTEX_LOCK(handle) \
  ((handle) == NULL ? (void)((handle) = PTHREAD_MUTEX_INITIALIZER) : (void)0, \
   pthread_mutex_lock(&(handle)))
#define MUTEX_UNLOCK(handle) \
  ((handle) == NULL ? (void)((handle) = PTHREAD_MUTEX_INITIALIZER) : (void)0, \
   pthread_mutex_unlock(&(handle)))
#define MUTEX_DESTROY(handle) pthread_mutex_destroy(&(handle))
#define COND_CREATE(handle) pthread_cond_init(&(handle), NULL)
#define COND_SIGNAL(handle) pthread_cond_signal(&(handle))
#define COND_DESTROY(handle) pthread_cond_destroy(&(handle))
#endif

#endif /* MAR_POSIX_COMPAT_H */

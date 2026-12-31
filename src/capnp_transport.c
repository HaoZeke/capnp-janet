#define _POSIX_C_SOURCE 200809L
#include <capnp-janet/capnp_pointer.h>
#include <capnp-janet/capnp_transport.h>

#include "capnp_internal.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

/* A pipe needs write(), which has no MSG_NOSIGNAL equivalent.
 *
 * kj 1.6.1 does not mask SIGPIPE around a write.
 * UnixEventPort::ignoreSigpipe() installs signal(SIGPIPE, SIG_IGN)
 * once (src/kj/async-unix.c++:218-231). The write paths then call
 * ::writev or ::sendmsg with a zero flags word (src/kj/io.c++:450,
 * src/kj/async-io-unix.c++:778, src/kj/async-io-unix.c++:815). An
 * ignored signal that is not blocked is discarded, so those writes
 * do not leave SIGPIPE pending. Copying that into this library would
 * either change the host disposition or, while the caller already
 * blocks SIGPIPE, still queue the write: a blocked signal is pending
 * even when its disposition is SIG_IGN. There is no portable way to
 * tell the write's signal from one already pending for the process.
 * sigpending() is the union of the two sets, and on Linux both
 * kill() and write() report si_code SI_USER.
 *
 * Where sigtimedwait() exists, it dequeues a thread-pending signal
 * before a process-pending one. The write's SIGPIPE is thread
 * directed. After EPIPE we dequeue one. If the pending set is then
 * empty, the write coalesced with a signal this thread already had
 * and we put that signal back. If a signal is still pending, the one
 * removed was the write's and the process-directed signal stays.
 * POSIX does not require that order. kj does not rely on it; its
 * epoll poll uses sigtimedwait only to take signals the event loop
 * itself is waiting for (src/kj/async-unix.c++:695). With both a
 * thread and a process signal already pending, one is dropped. If
 * another thread takes the process-directed signal while the write
 * runs, one extra is raised.
 *
 * macOS and OpenBSD have no sigtimedwait (src/kj/async-unix.c++:43-46).
 * A blocking sigwait can hang if another thread takes the
 * process-directed signal first, the race kj describes at
 * src/kj/async-unix.c++:959-963. On those platforms a SIGPIPE that
 * was already pending is left untouched, so a process-directed
 * signal can still be joined by the write's thread-directed one.
 * pthread_sigmask, not sigprocmask, is what kj uses to change one
 * thread's mask (src/kj/async-unix.c++:192).
 */
#if !defined(__APPLE__) && !defined(__OpenBSD__)
static int sigpipe_pending(void) {
  sigset_t pending;
  if (sigpending(&pending) != 0)
    return 0;
  return sigismember(&pending, SIGPIPE) == 1;
}
#endif

static void release_write_sigpipe(const sigset_t *block, int had) {
#if !defined(__APPLE__) && !defined(__OpenBSD__)
  struct timespec ts;
  int signo;
  ts.tv_sec = 0;
  ts.tv_nsec = 0;
  do {
    signo = sigtimedwait(block, NULL, &ts);
  } while (signo < 0 && errno == EINTR);
  if (signo != SIGPIPE)
    return;
  if (had && !sigpipe_pending())
    pthread_kill(pthread_self(), SIGPIPE);
#else
  int signo;
  sigset_t pending;
  if (had)
    return;
  if (sigpending(&pending) != 0 || sigismember(&pending, SIGPIPE) != 1)
    return;
  while (sigwait(block, &signo) == EINTR)
    ;
#endif
}

static ssize_t write_nosigpipe(int fd, const void *buf, size_t count) {
  sigset_t block, old, pending;
  ssize_t n;
  int saved, had_sigpipe;
  sigemptyset(&block);
  sigaddset(&block, SIGPIPE);
  if (pthread_sigmask(SIG_BLOCK, &block, &old) != 0)
    return write(fd, buf, count);
  had_sigpipe = sigpending(&pending) != 0 ||
                sigismember(&pending, SIGPIPE) == 1;
  n = write(fd, buf, count);
  if (n < 0) {
    saved = errno;
    if (saved == EPIPE)
      release_write_sigpipe(&block, had_sigpipe);
    pthread_sigmask(SIG_SETMASK, &old, NULL);
    errno = saved;
    return n;
  }
  pthread_sigmask(SIG_SETMASK, &old, NULL);
  return n;
}

int capnp_write_all(int fd, const uint8_t *data, size_t len) {
  size_t off = 0;
  int flags = 0;
  int saved_errno = errno;
#ifdef MSG_NOSIGNAL
  flags = MSG_NOSIGNAL;
#elif defined(SO_NOSIGPIPE)
  int one = 1;
  setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
  while (off < len) {
    int saved = errno;
    ssize_t n = send(fd, data + off, len - off, flags);
    if (n < 0 && errno == ENOTSOCK) {
      n = write_nosigpipe(fd, data + off, len - off);
      if (n >= 0)
        errno = saved;
    }
    if (n < 0) {
      if (errno == EINTR)
        continue;
      return CAPNP_ERR_ALLOC;
    }
    if (n == 0)
      return CAPNP_ERR_ALLOC;
    off += (size_t)n;
  }
  errno = saved_errno;
  return CAPNP_OK;
}

static int read_full(int fd, uint8_t *p, size_t count) {
  size_t off = 0;
  while (off < count) {
    ssize_t n = read(fd, p + off, count - off);
    if (n < 0) {
      if (errno == EINTR)
        continue;
      return -1;
    }
    if (n == 0)
      return -1;
    off += (size_t)n;
  }
  return 0;
}

/* Reads the segment table into @buf, which has @cap bytes, and sums the
 * segment sizes. */
static int read_table(int fd, uint8_t *buf, size_t cap, uint32_t *table_out,
                      uint32_t *words_out) {
  uint32_t nsegs, i, table_bytes, total_words = 0;
  if (read_full(fd, buf, 4))
    return CAPNP_ERR_FRAMING;
  nsegs = capnp_load_le32(buf);
  nsegs += 1;
  if (nsegs == 0 || nsegs > CAPNP_MAX_STREAM_SEGMENTS)
    return CAPNP_ERR_FRAMING;
  table_bytes = 4 + nsegs * 4;
  if (table_bytes % 8)
    table_bytes += 4;
  if (table_bytes > cap)
    return CAPNP_ERR_BOUNDS;
  if (read_full(fd, buf + 4, table_bytes - 4))
    return CAPNP_ERR_FRAMING;
  for (i = 0; i < nsegs; i++) {
    uint32_t w = capnp_load_le32(buf + 4 + (size_t)i * 4);
    if (total_words > UINT32_MAX - w)
      return CAPNP_ERR_BOUNDS;
    total_words += w;
  }
  *table_out = table_bytes;
  *words_out = total_words;
  return CAPNP_OK;
}

int capnp_read_frame(int fd, uint8_t *buf, size_t cap, size_t *out_len) {
  uint32_t table_bytes, total_words;
  int rc;
  if (!buf || cap < 8 || !out_len)
    return CAPNP_ERR_ARG;
  rc = read_table(fd, buf, cap, &table_bytes, &total_words);
  if (rc)
    return rc;
  if (total_words > (cap - table_bytes) / 8)
    return CAPNP_ERR_BOUNDS;
  if (total_words &&
      read_full(fd, buf + table_bytes, (size_t)total_words * 8))
    return CAPNP_ERR_FRAMING;
  *out_len = table_bytes + (size_t)total_words * 8;
  return CAPNP_OK;
}

int capnp_read_frame_alloc(int fd, uint8_t **out, size_t *out_len) {
  uint8_t table[4 + CAPNP_MAX_STREAM_SEGMENTS * 4 + 4];
  uint32_t table_bytes, total_words;
  uint8_t *buf;
  int rc;
  if (!out || !out_len)
    return CAPNP_ERR_ARG;
  *out = NULL;
  rc = read_table(fd, table, sizeof(table), &table_bytes, &total_words);
  if (rc)
    return rc;
  if ((uint64_t)table_bytes / 8 + total_words > CAPNP_DEFAULT_TRAVERSAL_WORDS)
    return CAPNP_ERR_BOUNDS;
  buf = (uint8_t *)malloc(table_bytes + (size_t)total_words * 8);
  if (!buf)
    return CAPNP_ERR_ALLOC;
  memcpy(buf, table, table_bytes);
  if (total_words &&
      read_full(fd, buf + table_bytes, (size_t)total_words * 8)) {
    free(buf);
    return CAPNP_ERR_FRAMING;
  }
  *out = buf;
  *out_len = table_bytes + (size_t)total_words * 8;
  return CAPNP_OK;
}

static int send_link(void *ctx, const uint8_t *data, size_t len) {
  capnp_link_t *link = (capnp_link_t *)ctx;
  return capnp_write_all(link->fd, data, len);
}

int capnp_link_from_fd(capnp_link_t *link, int fd) {
  if (!link || fd < 0)
    return CAPNP_ERR_ARG;
  memset(link, 0, sizeof(*link));
  link->fd = fd;
  capnp_rpc_init(&link->conn, send_link, link);
  return CAPNP_OK;
}

static int parse_v4(const char *host, struct in_addr *out) {
  const char *h = (host && host[0]) ? host : "127.0.0.1";
  return inet_pton(AF_INET, h, out) == 1 ? 0 : -1;
}

int capnp_listen_tcp(const char *host, uint16_t port, int *fd, uint16_t *bound_port) {
  int s, one = 1;
  struct sockaddr_in addr;
  socklen_t alen = sizeof(addr);
  if (!fd)
    return CAPNP_ERR_ARG;
  s = socket(AF_INET, SOCK_STREAM, 0);
  if (s < 0)
    return CAPNP_ERR_ALLOC;
  setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  if (parse_v4(host, &addr.sin_addr)) {
    close(s);
    return CAPNP_ERR_ARG;
  }
  if (bind(s, (struct sockaddr *)&addr, sizeof(addr)) || listen(s, 4)) {
    close(s);
    return CAPNP_ERR_ALLOC;
  }
  if (getsockname(s, (struct sockaddr *)&addr, &alen) == 0 && bound_port)
    *bound_port = ntohs(addr.sin_port);
  *fd = s;
  return CAPNP_OK;
}

int capnp_dial_tcp(const char *host, uint16_t port, int *fd) {
  int s;
  struct sockaddr_in addr;
  if (!fd)
    return CAPNP_ERR_ARG;
  s = socket(AF_INET, SOCK_STREAM, 0);
  if (s < 0)
    return CAPNP_ERR_ALLOC;
  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  if (parse_v4(host, &addr.sin_addr)) {
    close(s);
    return CAPNP_ERR_ARG;
  }
  if (connect(s, (struct sockaddr *)&addr, sizeof(addr))) {
    close(s);
    return CAPNP_ERR_ALLOC;
  }
  *fd = s;
  return CAPNP_OK;
}

/* A bound socket with nobody listening answers ECONNREFUSED. A live
 * listener accepts the connect, and anything else is left in place. */
static int unix_socket_is_stale(const char *path) {
  int s, rc;
  struct sockaddr_un addr;
  s = socket(AF_UNIX, SOCK_STREAM, 0);
  if (s < 0)
    return 0;
  memset(&addr, 0, sizeof(addr));
  addr.sun_family = AF_UNIX;
  memcpy(addr.sun_path, path, strlen(path) + 1);
  rc = connect(s, (struct sockaddr *)&addr, sizeof(addr));
  if (rc == 0) {
    close(s);
    return 0;
  }
  rc = errno;
  close(s);
  return rc == ECONNREFUSED;
}

int capnp_listen_unix(const char *path, int *fd) {
  int s;
  struct sockaddr_un addr;
  if (!path || !fd)
    return CAPNP_ERR_ARG;
  if (strlen(path) >= sizeof(addr.sun_path))
    return CAPNP_ERR_BOUNDS;
  {
    struct stat st;
    if (lstat(path, &st) == 0) {
      if (!S_ISSOCK(st.st_mode))
        return CAPNP_ERR_IO;
      if (!unix_socket_is_stale(path) || unlink(path) != 0)
        return CAPNP_ERR_IO;
    } else if (errno != ENOENT) {
      return CAPNP_ERR_IO;
    }
  }
  s = socket(AF_UNIX, SOCK_STREAM, 0);
  if (s < 0)
    return CAPNP_ERR_ALLOC;
  memset(&addr, 0, sizeof(addr));
  addr.sun_family = AF_UNIX;
  memcpy(addr.sun_path, path, strlen(path) + 1);
  if (bind(s, (struct sockaddr *)&addr, sizeof(addr)) || listen(s, 4)) {
    close(s);
    return CAPNP_ERR_ALLOC;
  }
  *fd = s;
  return CAPNP_OK;
}

int capnp_dial_unix(const char *path, int *fd) {
  int s;
  struct sockaddr_un addr;
  if (!path || !fd)
    return CAPNP_ERR_ARG;
  if (strlen(path) >= sizeof(addr.sun_path))
    return CAPNP_ERR_BOUNDS;
  s = socket(AF_UNIX, SOCK_STREAM, 0);
  if (s < 0)
    return CAPNP_ERR_ALLOC;
  memset(&addr, 0, sizeof(addr));
  addr.sun_family = AF_UNIX;
  memcpy(addr.sun_path, path, strlen(path) + 1);
  if (connect(s, (struct sockaddr *)&addr, sizeof(addr))) {
    close(s);
    return CAPNP_ERR_ALLOC;
  }
  *fd = s;
  return CAPNP_OK;
}

int capnp_accept_fd(int listen_fd, int *fd) {
  int s;
  if (!fd)
    return CAPNP_ERR_ARG;
  do {
    s = accept(listen_fd, NULL, NULL);
  } while (s < 0 && errno == EINTR);
  if (s < 0)
    return CAPNP_ERR_ALLOC;
  *fd = s;
  return CAPNP_OK;
}

static int link_from_fd_or_close(capnp_link_t *link, int fd) {
  int rc = capnp_link_from_fd(link, fd);
  if (rc && fd >= 0)
    close(fd);
  return rc;
}

int capnp_link_dial_tcp(capnp_link_t *link, const char *host, uint16_t port) {
  int fd, rc;
  rc = capnp_dial_tcp(host, port, &fd);
  if (rc)
    return rc;
  return link_from_fd_or_close(link, fd);
}

int capnp_link_dial_unix(capnp_link_t *link, const char *path) {
  int fd, rc;
  rc = capnp_dial_unix(path, &fd);
  if (rc)
    return rc;
  return link_from_fd_or_close(link, fd);
}

int capnp_link_accept(int listen_fd, capnp_link_t *link) {
  int fd, rc;
  rc = capnp_accept_fd(listen_fd, &fd);
  if (rc)
    return rc;
  return link_from_fd_or_close(link, fd);
}

/* serialize.c++ expectedSizeInWordsFromPrefix over the `words` whole
 * words at `p`. */
static uint64_t expected_words(const uint8_t *p, size_t words) {
  uint32_t nsegs, i;
  uint64_t total;
  if (words < 1)
    return 1;
  nsegs = capnp_load_le32(p) + 1u;
  if (nsegs == 0)
    return 1;
  total = nsegs / 2u + 1u;
  if ((uint64_t)nsegs > (uint64_t)words * 2u - 1u)
    nsegs = (uint32_t)(words * 2u - 1u);
  for (i = 0; i < nsegs; i++)
    total += capnp_load_le32(p + 4 + (size_t)i * 4);
  return total;
}

/* Reads into `p` until `min` bytes or end of stream, taking up to `max`.
 * Returns the count read, or -1 on an error. */
/* Reads at least `min` bytes unless the stream ends. Before a read that
 * would wait, `c` is told it is idle; -2 when that sent an Abort. */
static ssize_t read_some(capnp_rpc_conn_t *c, int fd, uint8_t *p, size_t min,
                         size_t max) {
  size_t got = 0;
  while (got < min) {
    struct pollfd pfd;
    ssize_t n;
    pfd.fd = fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    if (poll(&pfd, 1, 0) == 0 && capnp_rpc_idle(c) != CAPNP_OK)
      return -2;
    n = read(fd, p + got, max - got);
    if (n < 0) {
      if (errno == EINTR)
        continue;
      return -1;
    }
    if (n == 0)
      break;
    got += (size_t)n;
  }
  return (ssize_t)got;
}

#define PREMATURE_REASON "stream disconnected prematurely"
#define RPC_TYPE_FAILED 0
#define RPC_TYPE_DISCONNECTED 2

/* FlatArrayMessageReader's checks, then the vat. */
static int handle_words(capnp_rpc_conn_t *c, const uint8_t *p, size_t words) {
  if (capnp_load_le32(p) == UINT32_MAX) {
    capnp_rpc_abort_typed(c, RPC_TYPE_FAILED,
                          "expected segmentCount != 0 [0 != 0]; Message "
                          "segment count too large, caused overflow.");
    return CAPNP_ERR_FRAMING;
  }
  return capnp_rpc_handle(c, p, words * 8) ? CAPNP_ERR_KIND : CAPNP_OK;
}

/* BufferedMessageStream::readEntireMessage. */
static int read_entire(capnp_rpc_conn_t *c, int fd, const uint8_t *prefix,
                       size_t plen, uint64_t expected) {
  uint8_t *msg = NULL;
  int rc;
  for (;;) {
    uint8_t *grown;
    uint64_t again;
    ssize_t n;
    if (expected > CAPNP_DEFAULT_TRAVERSAL_WORDS) {
      char reason[160];
      snprintf(reason, sizeof reason,
               "expected expectedSizeInWords <= "
               "options.traversalLimitInWords [%llu <= %llu]; incoming RPC "
               "message exceeds size limit",
               (unsigned long long)expected,
               (unsigned long long)CAPNP_DEFAULT_TRAVERSAL_WORDS);
      free(msg);
      capnp_rpc_abort_typed(c, RPC_TYPE_FAILED, reason);
      return CAPNP_ERR_BOUNDS;
    }
    grown = (uint8_t *)malloc((size_t)expected * 8);
    if (grown == NULL) {
      free(msg);
      return CAPNP_ERR_ALLOC;
    }
    memcpy(grown, prefix, plen);
    free(msg);
    msg = grown;
    n = read_some(c, fd, msg + plen, (size_t)expected * 8 - plen,
                  (size_t)expected * 8 - plen);
    if (n < 0 || (size_t)n < (size_t)expected * 8 - plen) {
      free(msg);
      if (n == -2)
        return CAPNP_ERR_KIND;
      if (n >= 0)
        capnp_rpc_abort_typed(c, RPC_TYPE_DISCONNECTED, PREMATURE_REASON);
      return CAPNP_ERR_FRAMING;
    }
    again = expected_words(msg, (size_t)expected);
    if (again <= expected)
      break;
    prefix = msg;
    plen = (size_t)expected * 8;
    expected = again;
  }
  rc = handle_words(c, msg, (size_t)expected);
  free(msg);
  return rc;
}

int capnp_rpc_recv_fd(capnp_rpc_conn_t *c, int fd) {
  capnp_rpc_inbuf_t *in;
  const size_t cap = CAPNP_RPC_INBUF_WORDS * 8;
  int rc;
  if (!c || fd < 0)
    return CAPNP_ERR_ARG;
  rc = capnp_rpc_flow_check(c);
  if (rc != CAPNP_OK)
    return rc;
  in = capnp_rpc_inbuf(c);
  if (in == NULL)
    return CAPNP_ERR_ALLOC;
  capnp_rpc_defer_loopback(c);
  for (;;) {
    size_t avail = in->end - in->begin, words = avail / 8, need;
    uint64_t expected = expected_words(in->data + in->begin, words);
    ssize_t n;
    if (expected <= words) {
      const uint8_t *p = in->data + in->begin;
      in->begin += (size_t)expected * 8;
      if (in->begin == in->end)
        in->begin = in->end = 0;
      return handle_words(c, p, (size_t)expected);
    }
    if (expected > CAPNP_RPC_INBUF_WORDS / 2) {
      size_t begin = in->begin;
      in->begin = in->end = 0;
      return read_entire(c, fd, in->data + begin, avail, expected);
    }
    need = (size_t)expected * 8 - avail;
    if (cap - in->end < cap / 2) {
      memmove(in->data, in->data + in->begin, avail);
      in->begin = 0;
      in->end = avail;
    }
    n = read_some(c, fd, in->data + in->end, need, cap - in->end);
    if (n < 0)
      return n == -2 ? CAPNP_ERR_KIND : CAPNP_ERR_IO;
    in->end += (size_t)n;
    if ((size_t)n < need) {
      if (in->end > in->begin)
        capnp_rpc_abort_typed(c, RPC_TYPE_DISCONNECTED, PREMATURE_REASON);
      else
        capnp_rpc_abort_typed(c, RPC_TYPE_DISCONNECTED, "Peer disconnected.");
      return CAPNP_ERR_FRAMING;
    }
  }
}

int capnp_link_recv(capnp_link_t *link) {
  if (!link)
    return CAPNP_ERR_ARG;
  return capnp_rpc_recv_fd(&link->conn, link->fd);
}

void capnp_link_close(capnp_link_t *link) {
  if (!link)
    return;
  if (link->fd >= 0)
    close(link->fd);
  link->fd = -1;
  capnp_rpc_free(&link->conn);
}

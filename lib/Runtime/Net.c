// Standalone TCP transport. The graph sees neither file descriptors nor addresses.
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

struct endpoint {
  struct sockaddr_storage address;
  socklen_t length;
  char host[INET6_ADDRSTRLEN];
  unsigned port;
};

struct channel {
  int fd;
  int64_t generation, nonce;
};

// Parse canonical decimal argv values without signs, whitespace or wraparound.
static int decimal(const char *p, unsigned max, unsigned *out) {
  if (!*p || (p[0] == '0' && p[1]))
    return 0;
  unsigned n = 0;
  for (; *p; ++p) {
    unsigned digit = (unsigned)*p - '0';
    if (digit > 9 || digit > max || n > (max - digit) / 10)
      return 0;
    n = 10 * n + digit;
  }
  *out = n;
  return 1;
}

// Only the launcher chooses a numeric IP and port. Never resolve a graph value.
static int endpoint(const char *s, struct endpoint *out) {
  int v6 = *s == '[';
  const char *address = s + v6;
  const char *end = strchr(address, v6 ? ']' : ':');
  if (!end || end == address || (size_t)(end - address) >= sizeof out->host ||
      end[v6] != ':' || !decimal(end + v6 + 1, 65535, &out->port))
    return 0;
  memcpy(out->host, address, end - address);
  out->host[end - address] = '\0';
  if (v6) {
    struct sockaddr_in6 addr = {0};
    addr.sin6_family = AF_INET6;
    addr.sin6_port = htons(out->port);
    if (inet_pton(AF_INET6, out->host, &addr.sin6_addr) != 1)
      return 0;
    out->length = sizeof addr;
    memcpy(&out->address, &addr, sizeof addr);
  } else {
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(out->port);
    if (inet_pton(AF_INET, out->host, &addr.sin_addr) != 1)
      return 0;
    out->length = sizeof addr;
    memcpy(&out->address, &addr, sizeof addr);
  }
  return 1;
}

static volatile sig_atomic_t stopping = 0;
static void cancel_service(int number) {
  (void)number;
  stopping = stopping ? 2 : 1;
}

// A clock failure is a host failure. Propagate it to the supervisor so it
// still stops children and releases active sockets and shared mappings.
static inline int now_ms(int64_t *value) {
  struct timespec t;
  if (clock_gettime(CLOCK_MONOTONIC, &t) || t.tv_sec < 0 ||
      t.tv_sec > (INT64_MAX - MAX_SERVICE_TIMEOUT_MS - 999) / 1000 || t.tv_nsec < 0 ||
      t.tv_nsec >= 1000000000)
    return 0;
  *value = (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
  return 1;
}

static int64_t earlier(int64_t a, int64_t b) { return a < b ? a : b; }

// Consume the ticket on either outcome. Never retry a failed close on a
// descriptor number which might already have been reassigned.
static inline int retire(struct channel *channel) {
  int fd = channel->fd;
  *channel = (struct channel){.fd = -1};
  return fd < 0 || !close(fd);
}

static inline void abort_socket(int fd) {
  if (close(fd))
    gc_report(3, "{\"error\":\"socket_cleanup\"}\n");
}

static int matches(const struct channel *channel, const int64_t *handle) {
  return channel->fd >= 0 && channel->generation == handle[0] && channel->nonce == handle[1];
}

// Allocate a fresh token for each lifetime, including reused descriptor numbers.
static int issue(struct channel *channel, int fd, int64_t *generation) {
  int64_t nonce;
  int flags = fcntl(fd, F_GETFL);
  if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0 ||
      fcntl(fd, F_SETFD, FD_CLOEXEC) < 0 || *generation == INT64_MAX ||
      getentropy(&nonce, sizeof nonce)) {
    abort_socket(fd);
    return 0;
  }
  *channel = (struct channel){fd, ++*generation, nonce};
  return 1;
}

static int bind_grant(struct channel *listener, struct endpoint *grant, int64_t *generation) {
  int family = grant->address.ss_family;
  int fd = socket(family, SOCK_STREAM, 0);
  if (fd < 0)
    return 0;
  int one = 1;
  struct sockaddr_storage bound;
  socklen_t length = sizeof bound;
  if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one) ||
      (family == AF_INET6 && setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &one, sizeof one)) ||
      bind(fd, (struct sockaddr *)&grant->address, grant->length) ||
      getsockname(fd, (struct sockaddr *)&bound, &length) || length != grant->length ||
      bound.ss_family != family) {
    abort_socket(fd);
    return 0;
  }
  if (family == AF_INET) {
    struct sockaddr_in address;
    memcpy(&address, &bound, sizeof address);
    grant->port = ntohs(address.sin_port);
  } else {
    struct sockaddr_in6 address;
    memcpy(&address, &bound, sizeof address);
    grant->port = ntohs(address.sin6_port);
  }
  return issue(listener, fd, generation);
}

static int retry_io(void) {
  return errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK;
}

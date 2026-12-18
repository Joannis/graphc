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
    if (digit > 9 || n > (max - digit) / 10)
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

static int64_t now_ms(void) {
  struct timespec t;
  if (clock_gettime(CLOCK_MONOTONIC, &t) < 0) {
    fputs("{\"error\":\"clock\"}\n", stderr);
    exit(3);
  }
  return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static int64_t earlier(int64_t a, int64_t b) { return a < b ? a : b; }

enum io_status { IO_READY, IO_TIMEOUT, IO_FAILED, IO_CANCELLED, IO_EOF };

// Retrying short I/O and EINTR must not extend an absolute deadline. Limit
// the sleep to cover a signal arriving between the flag check and poll.
static enum io_status wait_for(int fd, short events, int64_t deadline, int drain) {
  for (;;) {
    if (stopping > drain)
      return IO_CANCELLED;
    int64_t left = deadline - now_ms();
    if (left <= 0)
      return IO_TIMEOUT;
    struct pollfd request = {fd, events, 0};
    int ready = poll(&request, 1, (int)earlier(left, 50));
    if (ready > 0) {
      if (stopping > drain)
        return IO_CANCELLED;
      if (now_ms() >= deadline)
        return IO_TIMEOUT;
      return request.revents & POLLNVAL ? IO_FAILED : IO_READY;
    }
    if (ready < 0 && errno != EINTR)
      return IO_FAILED;
  }
}

static void retire(struct channel *channel) {
  if (channel->fd >= 0)
    close(channel->fd);
  *channel = (struct channel){.fd = -1};
}

static int matches(const struct channel *channel, const int64_t *handle) {
  return channel->fd >= 0 && channel->generation == handle[0] && channel->nonce == handle[1];
}

// Allocate a fresh token for each lifetime, including reused descriptor numbers.
static int issue(struct channel *channel, int fd, int64_t *generation) {
  int64_t nonce;
  int flags = fcntl(fd, F_GETFL);
  if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0 || *generation == INT64_MAX ||
      getentropy(&nonce, sizeof nonce) < 0) {
    close(fd);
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
    close(fd);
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

static enum io_status accept_peer(int fd, int64_t deadline, struct channel *peer,
                                  int64_t *generation) {
  for (;;) {
    enum io_status status = wait_for(fd, POLLIN, deadline, 0);
    if (status != IO_READY)
      return status;
    int accepted = accept(fd, NULL, NULL);
    if (accepted >= 0)
      return issue(peer, accepted, generation) ? IO_READY : IO_FAILED;
    if (!retry_io() && errno != ECONNABORTED)
      return IO_FAILED;
  }
}

static enum io_status receive_some(int fd, int64_t deadline, uint8_t *buffer, size_t capacity,
                                   int64_t *count) {
  for (;;) {
    enum io_status status = wait_for(fd, POLLIN, deadline, 0);
    if (status != IO_READY)
      return status;
    ssize_t n = recv(fd, buffer, capacity, 0);
    if (n >= 0) {
      *count = n;
      return n ? IO_READY : IO_EOF;
    }
    if (!retry_io())
      return IO_FAILED;
  }
}

static enum io_status send_all(int fd, int64_t deadline, const uint8_t *buffer, size_t size,
                               int64_t *count) {
  while ((size_t)*count < size) {
    enum io_status status = wait_for(fd, POLLOUT, deadline, 1);
    if (status != IO_READY)
      return status;
    ssize_t n = send(fd, buffer + *count, size - *count, 0);
    if (n > 0)
      *count += n;
    else if (!n || !retry_io())
      return IO_FAILED;
  }
  return IO_READY;
}

// Closing with unread input can reset the connection before the client sees
// the response (for example, rejecting an oversized upload). Signal EOF first
// and discard a bounded tail. Never extend the peer's original deadline.
static void finish_send(int fd, int64_t deadline) {
  if (shutdown(fd, SHUT_WR))
    return;
  deadline = earlier(deadline, now_ms() + 250);
  uint8_t tail[16384];
  int64_t remaining = GRAPHC_MAX_INPUT;
  while (remaining > 0) {
    int64_t count;
    if (receive_some(fd, deadline, tail, (size_t)earlier(sizeof tail, remaining), &count) !=
        IO_READY)
      break;
    remaining -= count;
  }
}

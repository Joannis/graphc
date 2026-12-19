// Deliberately awkward, unencrypted test transport. Exercise readiness
// inversion, partial writes and buffered plaintext without a TLS dependency.
#include "graphc/Runtime/Transport.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>

struct peer {
  FILE *log;
  int fd, reading, acknowledged, shutting_down;
  char input[2];
  size_t used, next;
  const void *retry;
  size_t retry_size;
};

static void mark(FILE *log, char c) {
  if (fputc(c, log) == EOF || fflush(log))
    abort();
}

static void *configure(void) {
  const char *path = graphc_native_option("log");
  if (!path || graphc_native_option("absent") || graphc_native_option(NULL))
    return NULL;
  FILE *log = fopen(path, "w");
  if (log)
    mark(log, 'C');
  return log;
}

static void destroy(void *log) {
  mark(log, 'D');
  if (fclose(log))
    abort();
}

static void *open_peer(void *log, int fd) {
  struct peer *p = calloc(1, sizeof *p);
  if (!p)
    return NULL;
  p->log = log;
  p->fd = fd;
  mark(log, 'O');
  return p;
}

static void close_peer(void *value) {
  struct peer *p = value;
  mark(p->log, 'X');
  free(p);
}

static int read_byte(int fd, char *out) {
  ssize_t n = recv(fd, out, 1, 0);
  if (n == 1)
    return GCTR_OK;
  if (n == 0)
    return GCTR_ABORTED;
  return errno == EAGAIN || errno == EWOULDBLOCK ? GCTR_READ : GCTR_ERROR;
}

static int negotiate(void *value) {
  struct peer *p = value;
  char byte;
  int rc = read_byte(p->fd, &byte);
  if (rc != GCTR_OK)
    return rc;
  return byte == '!' ? GCTR_OK : GCTR_ERROR;
}

static int receive(void *value, void *data, size_t size, size_t *count) {
  struct peer *p = value;
  if (size != 1 || p->next == 2)
    return GCTR_ERROR;
  if (!p->reading++) {
    mark(p->log, 'R');
    return GCTR_WRITE;
  }
  while (p->used < 2) {
    int rc = read_byte(p->fd, &p->input[p->used]);
    if (rc != GCTR_OK)
      return rc;
    ++p->used;
  }
  *(char *)data = p->input[p->next++];
  *count = 1;
  return GCTR_OK;
}

static int pending(void *value) {
  struct peer *p = value;
  return p->used == 2 && p->next == 1;
}

static int transmit(void *value, const void *data, size_t size, size_t *count) {
  struct peer *p = value;
  if (!p->retry) {
    p->retry = data;
    p->retry_size = size;
    if (send(p->fd, "?", 1, 0) != 1)
      return GCTR_ERROR;
    mark(p->log, 'W');
    return GCTR_READ;
  }
  if (!p->acknowledged) {
    char ack;
    int rc = read_byte(p->fd, &ack);
    if (rc != GCTR_OK)
      return rc;
    if (ack != '+' || data != p->retry || size != p->retry_size)
      return GCTR_ERROR;
    p->acknowledged = 1;
  }
  if (!size || send(p->fd, data, 1, 0) != 1)
    return GCTR_ERROR;
  *count = 1;
  return GCTR_OK;
}

static int finish(void *value) {
  struct peer *p = value;
  if (!p->shutting_down++)
    return GCTR_WRITE;
  mark(p->log, 'S');
  return GCTR_OK;
}

const GCTransport graphc_transport = {GRAPHC_TRANSPORT_ABI,
                                      "fixture",
                                      "1",
                                      configure,
                                      destroy,
                                      open_peer,
                                      negotiate,
                                      receive,
                                      transmit,
                                      pending,
                                      finish,
                                      close_peer};

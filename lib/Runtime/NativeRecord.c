// Command-only, opt-in capture. Services never open recording files. Keep
// the transcript private until the complete return value has been checked.
#include <fcntl.h>
#include <sys/stat.h>

static int record_fd = -1;
static char record_bytes[GRAPHC_NATIVE_RECORD + 1];
static FILE *record_stream;

// The operator owns the parent directory. Do not remove a replacement path.
// A failed close consumes the fd, so take the identity before closing it.
static int remove_record(const struct stat *created) {
  struct stat current;
  if (lstat(record_path, &current))
    return errno == ENOENT;
  if (created->st_dev != current.st_dev || created->st_ino != current.st_ino)
    return 0;
  return !unlink(record_path) || errno == ENOENT;
}

static void record_abort(void) {
  int failed = 0;
  if (record_stream) {
    failed = fclose(record_stream) != 0;
    record_stream = NULL;
  }
  if (record_fd >= 0) {
    struct stat created;
    if (fstat(record_fd, &created) || !remove_record(&created))
      failed = 1;
    if (close(record_fd))
      failed = 1;
    record_fd = -1;
  }
  // An exit handler cannot override the primary error or retry a close.
  if (failed)
    gc_report(2, "{\"error\":\"record_cleanup\"}\n");
}

// The memory stream is bounded. An immediate write error or one deferred
// until flush must abort capture, even if the stdio cursor still fits.
static inline void record_require(int ok) {
  if (!ok)
    native_error("capability_limit", "", 0);
}

static size_t record_check(void) {
  record_require(gc_flush(record_stream));
  long end = ftell(record_stream);
  record_require(end >= 0 && (unsigned long)end <= GRAPHC_NATIVE_RECORD);
  return (size_t)end;
}

static void record_begin(void) {
  if (!record_path && !probe_stream)
    return;
  record_require(*record_header != 0);
  if (atexit(record_abort) ||
      (!probe_stream &&
       (record_fd = open(record_path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600)) < 0) ||
      !(record_stream = fmemopen(record_bytes, sizeof record_bytes, "w")))
    native_error("file", "", 0);
  record_require(fputs(record_header, record_stream) != EOF);
  record_check();
}

static void record_buffer(unsigned kind, const uint8_t *data, uint64_t size) {
  FILE *out = record_stream;
  if (kind == GC_NATIVE_BYTES) {
    record_require(fputs("{\"hex\":\"", out) != EOF);
    for (uint64_t i = 0; i < size; ++i)
      record_require(fprintf(out, "%02x", (unsigned)data[i]) >= 0);
    record_require(fputs("\"}", out) != EOF);
  } else if (kind == GC_NATIVE_UTF8) {
    record_require(fputc('"', out) != EOF);
    for (uint64_t i = 0; i < size; ++i) {
      // Only JSON control bytes need escaping. Non-ASCII sequences have
      // already passed strict validation at the memory boundary.
      record_require(data[i] < 128 ? write_point(out, data[i]) : fputc(data[i], out) != EOF);
    }
    record_require(fputc('"', out) != EOF);
  } else {
    record_require(kind == GC_NATIVE_I64 && !(size % 8));
    record_require(fputc('[', out) != EOF);
    for (uint64_t i = 0; i < size; i += 8) {
      uint64_t bits = 0;
      for (unsigned j = 0; j < 8; ++j)
        bits = bits << 8 | data[i + j];
      int64_t value;
      memcpy(&value, &bits, sizeof value);
      record_require(fprintf(out, "%s%" PRId64, i ? "," : "", value) >= 0);
    }
    record_require(fputc(']', out) != EOF);
  }
}

static void record_args(const struct native_operation *op, const GCNativeCallV2 *call) {
  if (!record_stream)
    return;
  record_require(fprintf(record_stream, "%s{\"case\":0,\"name\":\"%s\",\"args\":[",
                         native_calls > 1 ? "," : "", op->name) >= 0);
  unsigned at = 0;
  for (unsigned i = 0; i < op->count; ++i) {
    if (i)
      record_require(fputc(',', record_stream) != EOF);
    const GCNativeSpan *span = call->inputs + i;
    if (span->kind) {
      record_buffer(span->kind, span->data, span->size);
      at += 3;
    } else {
      record_require(write_item(record_stream, op->params[i], call->base.arguments + at));
      at += op->params[i]->width;
    }
  }
  record_require(fputs("],\"result\":", record_stream) != EOF);
  record_check();
}

static void record_result(const struct native_operation *op, const int64_t *words,
                          const GCNativeBuffer *buffer) {
  if (!record_stream)
    return;
  if (buffer)
    record_buffer(buffer->kind, buffer->data, buffer->written);
  else
    record_require(write_item(record_stream, op->result, words));
  record_require(fputc('}', record_stream) != EOF);
  record_check();
}

static void record_finish(void) {
  if (!record_stream)
    return;
  record_require(fputs("]}", record_stream) != EOF);
  size_t end = record_check();
  int failed = fclose(record_stream);
  record_stream = NULL;
  record_require(!failed);
  // A supervised probe uses a single bounded transcript line followed
  // by the command's ordinary result. No launch credentials are recorded.
  if (probe_stream) {
    if (fwrite(record_bytes, 1, end, stdout) != end || putchar('\n') == EOF ||
        !gc_flush(stdout))
      native_error("file", "", 0);
    return;
  }
  struct stat created;
  if (fstat(record_fd, &created))
    native_error("file", "", 0);
  size_t at = 0;
  while (at < end) {
    ssize_t n = write(record_fd, record_bytes + at, end - at);
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      native_error("file", "", 0);
    at += (size_t)n;
  }
  int fd = record_fd;
  record_fd = -1;
  if (close(fd))
    native_error(remove_record(&created) ? "file" : "record_cleanup", "", 0);
}

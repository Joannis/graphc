// Command-only, opt-in capture. Services never open recording files. Keep
// the transcript private until the complete return value has been checked.
#include <fcntl.h>
#include <sys/stat.h>

static int record_fd = -1;
static char record_bytes[GRAPHC_NATIVE_RECORD + 1];
static FILE *record_stream;

static void record_abort(void) {
  if (record_stream) {
    fclose(record_stream);
    record_stream = NULL;
  }
  if (record_fd >= 0) {
    struct stat created, current;
    if (!fstat(record_fd, &created) && !lstat(record_path, &current) &&
        created.st_dev == current.st_dev && created.st_ino == current.st_ino)
      unlink(record_path);
    close(record_fd);
    record_fd = -1;
  }
}

static void record_begin(void) {
  if (!record_path && !probe_stream)
    return;
  if (!*record_header)
    native_error("capability_limit", "", 0);
  if (atexit(record_abort) ||
      (!probe_stream &&
       (record_fd = open(record_path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600)) < 0) ||
      !(record_stream = fmemopen(record_bytes, sizeof record_bytes, "w")))
    native_error("file", "", 0);
  fputs(record_header, record_stream);
}

static void record_check(void) {
  if (fflush(record_stream) || ferror(record_stream) ||
      (unsigned long)ftell(record_stream) > GRAPHC_NATIVE_RECORD)
    native_error("capability_limit", "", 0);
}

static void record_buffer(unsigned kind, const uint8_t *data, uint64_t size) {
  FILE *out = record_stream;
  if (kind == GC_NATIVE_BYTES) {
    fputs("{\"hex\":\"", out);
    for (uint64_t i = 0; i < size; ++i)
      fprintf(out, "%02x", data[i]);
    fputs("\"}", out);
  } else if (kind == GC_NATIVE_UTF8) {
    fputc('"', out);
    for (uint64_t i = 0; i < size; ++i) {
      // Only JSON control bytes need escaping. Non-ASCII sequences have
      // already passed strict validation at the memory boundary.
      if (data[i] < 128)
        write_point(out, data[i]);
      else
        fputc(data[i], out);
    }
    fputc('"', out);
  } else {
    fputc('[', out);
    for (uint64_t i = 0; i < size; i += 8) {
      uint64_t bits = 0;
      for (unsigned j = 0; j < 8; ++j)
        bits = bits << 8 | data[i + j];
      int64_t value;
      memcpy(&value, &bits, sizeof value);
      fprintf(out, "%s%" PRId64, i ? "," : "", value);
    }
    fputc(']', out);
  }
}

static void record_args(const struct native_operation *op, const GCNativeCallV2 *call) {
  if (!record_stream)
    return;
  fprintf(record_stream, "%s{\"case\":0,\"name\":\"%s\",\"args\":[",
          native_calls > 1 ? "," : "", op->name);
  unsigned at = 0;
  for (unsigned i = 0; i < op->count; ++i) {
    if (i)
      fputc(',', record_stream);
    const GCNativeSpan *span = call->inputs + i;
    if (span->kind) {
      record_buffer(span->kind, span->data, span->size);
      at += 3;
    } else {
      write_item(record_stream, op->params[i], call->base.arguments + at);
      at += op->params[i]->width;
    }
  }
  fputs("],\"result\":", record_stream);
  record_check();
}

static void record_result(const struct native_operation *op, const int64_t *words,
                          const GCNativeBuffer *buffer) {
  if (!record_stream)
    return;
  if (buffer)
    record_buffer(buffer->kind, buffer->data, buffer->written);
  else
    write_item(record_stream, op->result, words);
  fputc('}', record_stream);
  record_check();
}

static void record_finish(void) {
  if (!record_stream)
    return;
  fputs("]}", record_stream);
  record_check();
  size_t end = (size_t)ftell(record_stream);
  int failed = fclose(record_stream);
  record_stream = NULL;
  if (failed || end > GRAPHC_NATIVE_RECORD)
    native_error("capability_limit", "", 0);
  // A supervised probe uses a single bounded transcript line followed
  // by the command's ordinary result. No launch credentials are recorded.
  if (probe_stream) {
    if (fwrite(record_bytes, 1, end, stdout) != end || putchar('\n') == EOF)
      native_error("file", "", 0);
    return;
  }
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
    native_error("file", "", 0);
}

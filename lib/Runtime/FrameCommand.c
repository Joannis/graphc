#ifdef GRAPHC_MAX_INPUT
extern void GRAPHC_ENTRY(const int64_t *inputs, int64_t *outputs, const uint8_t *data,
                         uint64_t size);

static int run_with_input(const int64_t *inputs, int64_t *outputs) {
  size_t capacity = 8192, size = 0;
  uint8_t *data = NULL;
  for (;;) {
    uint8_t *next = (uint8_t *)realloc(data, capacity);
    if (!next) {
      free(data);
      fputs("{\"error\":\"memory\"}\n", stderr);
      return 3;
    }
    data = next;
    size += fread(data + size, 1, capacity - size, stdin);
    if (ferror(stdin)) {
      free(data);
      fputs("{\"error\":\"input\"}\n", stderr);
      return 3;
    }
    if (size > GRAPHC_MAX_INPUT) {
      free(data);
      fputs("{\"error\":\"limit\",\"message\":\"input exceeds 16 MiB\"}\n", stderr);
      return 1;
    }
    if (feof(stdin))
      break;
    capacity *= 2;
    if (capacity > GRAPHC_MAX_INPUT)
      capacity = GRAPHC_MAX_INPUT + 1;
  }
  GRAPHC_ENTRY(inputs, outputs, data, size);
  free(data);
  return 0;
}
#else
extern void GRAPHC_ENTRY(const int64_t *inputs, int64_t *outputs);
#endif

int main(int argc, char **argv) {
  if (argc != GRAPHC_COUNT + 1) {
    fprintf(stderr, "{\"error\":\"arity\",\"expected\":%d}\n", GRAPHC_COUNT);
    return 1;
  }
  int64_t inputs[64] = {0};
  int64_t outputs[64] = {0};
  unsigned at = 0;
  for (int i = 0; i < GRAPHC_COUNT; ++i) {
    const char *cursor = argv[i + 1];
    const struct spec *param = signature[i];
    if (!read_item(param, &cursor, inputs + at) || *skip(cursor)) {
      static const char *names[] = {"i64", "bool", "array", "record", "enum", "result"};
      fprintf(stderr, "{\"error\":\"argument\",\"index\":%d,\"expected\":\"%s\"}\n", i,
              names[param->kind]);
      return 1;
    }
    at += param->width;
  }
#ifdef GRAPHC_MAX_INPUT
  int error = run_with_input(inputs, outputs);
  if (error)
    return error;
#else
  GRAPHC_ENTRY(inputs, outputs);
#endif
  if (!write_item(signature[GRAPHC_COUNT], outputs))
    return 3;
  putchar('\n');
  return fflush(stdout) == EOF || ferror(stdout) ? 3 : 0;
}

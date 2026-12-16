extern void GRAPHC_ENTRY(const int64_t *inputs, int64_t *outputs);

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
  GRAPHC_ENTRY(inputs, outputs);
  if (!write_item(signature[GRAPHC_COUNT], outputs))
    return 3;
  putchar('\n');
  return fflush(stdout) == EOF || ferror(stdout) ? 3 : 0;
}

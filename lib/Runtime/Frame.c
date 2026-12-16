// Typed host adapter for the frame ABI. Descriptors and labels are generated
// from a checked signature. The input cursor never escapes the argv string.
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum kind { INTEGER, BOOLEAN, ARRAY, RECORD, ENUMERATION, RESULT };
struct spec {
  enum kind kind;
  unsigned width, count;
  const char *const *names;
  const struct spec *const *parts;
};

static const char *skip(const char *p) {
  while (*p == ' ' || *p == '\n' || *p == '\t' || *p == '\r')
    ++p;
  return p;
}

static int take(const char **cursor, char wanted) {
  const char *p = skip(*cursor);
  if (*p != wanted)
    return 0;
  *cursor = p + 1;
  return 1;
}

// All type labels are bounded ASCII identifiers. Also accept their JSON
// Unicode escapes so equivalent object keys cannot evade duplicate detection.
static int label(const struct spec *type, const char **cursor) {
  if (!take(cursor, '"'))
    return -1;
  const char *p = *cursor;
  char word[64];
  unsigned n = 0;
  while (*p != '"') {
    if (!*p || n >= sizeof(word) - 1)
      return -1;
    unsigned c = (unsigned char)*p++;
    if (c == '\\') {
      if (*p++ != 'u')
        return -1;
      c = 0;
      for (int i = 0; i < 4; ++i) {
        char h = *p++;
        unsigned digit;
        if ('0' <= h && h <= '9')
          digit = h - '0';
        else if ('a' <= h && h <= 'f')
          digit = h - 'a' + 10;
        else if ('A' <= h && h <= 'F')
          digit = h - 'A' + 10;
        else
          return -1;
        c = 16 * c + digit;
      }
    }
    if (!c || c > 127)
      return -1;
    word[n++] = (char)c;
  }
  word[n] = 0;
  *cursor = p + 1;
  for (unsigned i = 0; i < type->count; ++i)
    if (!strcmp(word, type->names[i]))
      return (int)i;
  return -1;
}

static unsigned offset(const struct spec *type, unsigned i) {
  unsigned n = type->kind == RESULT;
  for (unsigned j = 0; j < i; ++j)
    n += type->parts[j]->width;
  return n;
}

static int read_item(const struct spec *type, const char **cursor, int64_t *out) {
  const char *p = skip(*cursor);
  switch (type->kind) {
  case INTEGER: {
    const char *digits = p + (*p == '-');
    if (*digits < '0' || *digits > '9' ||
        (*digits == '0' && '0' <= digits[1] && digits[1] <= '9'))
      return 0;
    errno = 0;
    char *end;
    intmax_t n = strtoimax(p, &end, 10);
    if (errno || n < INT64_MIN || n > INT64_MAX)
      return 0;
    *out = (int64_t)n;
    *cursor = end;
    return 1;
  }
  case BOOLEAN:
    if (!strncmp(p, "true", 4)) {
      *out = 1;
      *cursor = p + 4;
      return 1;
    }
    if (!strncmp(p, "false", 5)) {
      *out = 0;
      *cursor = p + 5;
      return 1;
    }
    return 0;
  case ENUMERATION:
    *out = label(type, cursor);
    return *out >= 0;
  case ARRAY:
    if (!take(cursor, '['))
      return 0;
    for (unsigned i = 0; i < type->count; ++i) {
      if ((i && !take(cursor, ',')) ||
          !read_item(type->parts[0], cursor, out + i * type->parts[0]->width))
        return 0;
    }
    return take(cursor, ']');
  case RESULT:
  case RECORD: {
    if (!take(cursor, '{'))
      return 0;
    uint64_t seen = 0;
    unsigned fields = type->kind == RESULT ? 1 : type->count;
    for (unsigned i = 0; i < fields; ++i) {
      if (i && !take(cursor, ','))
        return 0;
      int key = label(type, cursor);
      if (key < 0 || (seen & (UINT64_C(1) << key)) || !take(cursor, ':'))
        return 0;
      seen |= UINT64_C(1) << key;
      if (type->kind == RESULT)
        *out = key == 0;
      if (!read_item(type->parts[key], cursor, out + offset(type, (unsigned)key)))
        return 0;
    }
    return take(cursor, '}');
  }
  }
  return 0;
}

static int write_item(const struct spec *type, const int64_t *words) {
  switch (type->kind) {
  case INTEGER:
    printf("%" PRId64, *words);
    return 1;
  case BOOLEAN:
    fputs(*words ? "true" : "false", stdout);
    return 1;
  case ENUMERATION:
    if ((uint64_t)*words >= type->count)
      return 0;
    printf("\"%s\"", type->names[*words]);
    return 1;
  case ARRAY:
    putchar('[');
    for (unsigned i = 0; i < type->count; ++i) {
      if (i)
        putchar(',');
      if (!write_item(type->parts[0], words + i * type->parts[0]->width))
        return 0;
    }
    putchar(']');
    return 1;
  case RECORD:
  case RESULT: {
    putchar('{');
    unsigned fields = type->kind == RESULT ? 1 : type->count;
    for (unsigned i = 0; i < fields; ++i) {
      unsigned key = type->kind == RESULT ? (*words ? 0 : 1) : i;
      if (i)
        putchar(',');
      printf("\"%s\":", type->names[key]);
      if (!write_item(type->parts[key], words + offset(type, key)))
        return 0;
    }
    putchar('}');
    return 1;
  }
  }
  return 0;
}

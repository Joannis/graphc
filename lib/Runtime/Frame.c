// Typed host adapter for the frame ABI. Descriptors and labels are generated
// from a checked signature. The input cursor never escapes the argv string.
#include <errno.h>
#include <float.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum kind {
  INTEGER,
  UNSIGNED_INTEGER,
  FLOATING,
  BOOLEAN,
  ARRAY,
  RECORD,
  ENUMERATION,
  VARIANT,
  RESULT,
  VECTOR,
  STRING
};
struct spec {
  enum kind kind;
  const char *description;
  unsigned width, count, bits;
  const char *const *names;
  const struct spec *const *parts;
  uint64_t format, owners;
};
#ifdef GRAPHC_MEMORY_BYTES
static int read_owner(const struct spec *, const char **, int64_t *);
static int collection_result(const struct spec *, uint64_t, FILE *);
#endif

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

static int scalar_value(uint64_t c) { return c <= 0x10ffff && !(0xd800 <= c && c <= 0xdfff); }

static int code_unit(const char **cursor, unsigned *unit) {
  const char *p = *cursor;
  unsigned n = 0;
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
      return 0;
    n = 16 * n + digit;
  }
  *unit = n;
  *cursor = p;
  return 1;
}

// Decode one JSON string element. Both raw UTF-8 and escaped UTF-16 must
// represent a single Unicode scalar. A zero from \u0000 is ordinary data.
static int code_point(const char **cursor, unsigned *value) {
  const char *p = *cursor;
  unsigned c = (unsigned char)*p++;
  if (c < 32 || c == '"')
    return 0;
  if (c == '\\') {
    c = (unsigned char)*p++;
    switch (c) {
    case '"':
    case '/':
    case '\\':
      break;
    case 'b':
      c = '\b';
      break;
    case 'f':
      c = '\f';
      break;
    case 'n':
      c = '\n';
      break;
    case 'r':
      c = '\r';
      break;
    case 't':
      c = '\t';
      break;
    case 'u':
      if (!code_unit(&p, &c))
        return 0;
      if (0xd800 <= c && c <= 0xdbff) {
        if (*p != '\\' || p[1] != 'u')
          return 0;
        p += 2;
        unsigned low;
        if (!code_unit(&p, &low) || low < 0xdc00 || low > 0xdfff)
          return 0;
        c = 0x10000 + ((c - 0xd800) << 10) + (low - 0xdc00);
      }
      break;
    default:
      return 0;
    }
  } else if (c >= 128) {
    if (c < 0xc2 || c > 0xf4)
      return 0;
    unsigned extra = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
    unsigned minimum = extra == 1 ? 0x80 : extra == 2 ? 0x800 : 0x10000;
    c &= 0x3f >> extra;
    for (unsigned i = 0; i < extra; ++i) {
      unsigned byte = (unsigned char)*p++;
      if ((byte & 0xc0) != 0x80)
        return 0;
      c = (c << 6) | (byte & 0x3f);
    }
    if (c < minimum)
      return 0;
  }
  if (!scalar_value(c))
    return 0;
  *cursor = p;
  *value = c;
  return 1;
}

// Resolve escaped and raw object keys before checking for duplicate fields.
static int label(const struct spec *type, const char **cursor) {
  if (!take(cursor, '"'))
    return -1;
  char word[64];
  unsigned n = 0;
  while (**cursor != '"') {
    unsigned c;
    if (n >= sizeof(word) - 1 || !code_point(cursor, &c) || !c || c > 127)
      return -1;
    word[n++] = (char)c;
  }
  word[n] = 0;
  ++*cursor;
  for (unsigned i = 0; i < type->count; ++i)
    if (!strcmp(word, type->names[i]))
      return (int)i;
  return -1;
}

static int fits_integer(const struct spec *type, int64_t n) {
  if (type->bits == 64)
    return 1;
  if (type->kind == UNSIGNED_INTEGER)
    return (uint64_t)n < (UINT64_C(1) << type->bits);
  int64_t limit = INT64_C(1) << (type->bits - 1);
  return -limit <= n && n < limit;
}

static int pack_float(unsigned bits, double n, int64_t *out) {
  if (bits == 32) {
    // At the midpoint above the largest binary32, rounding would yield
    // infinity. Avoid even a temporary out-of-range conversion.
    if (n >= 0x1.ffffffp127 || n <= -0x1.ffffffp127)
      return 0;
    float f = n > FLT_MAX ? FLT_MAX : n < -FLT_MAX ? -FLT_MAX : (float)n;
    uint32_t word;
    memcpy(&word, &f, sizeof(word));
    *out = f == 0 ? 0 : word;
  } else if (n == 0) {
    *out = 0;
  } else {
    memcpy(out, &n, sizeof(n));
  }
  return 1;
}

static int digit(char ch) { return '0' <= ch && ch <= '9'; }

// Check the JSON grammar before asking libc for the numeric conversion.
// Even when targeting a float, integer tokens must fit the graph value model.
static int read_number(const struct spec *type, const char **cursor, int64_t *out) {
  const char *start = skip(*cursor);
  int negative = *start == '-';
  const char *digits = start + negative, *p = digits;
  if (!digit(*p) || (*p == '0' && digit(p[1])))
    return 0;
  int nonzero = 0;
  while (digit(*p))
    nonzero |= *p++ != '0';
  char *end;
  if (*p == '.' || *p == 'e' || *p == 'E') {
    if (type->kind != FLOATING)
      return 0;
    if (*p == '.') {
      ++p;
      if (!digit(*p))
        return 0;
      while (digit(*p))
        nonzero |= *p++ != '0';
    }
    if (*p == 'e' || *p == 'E') {
      ++p;
      if (*p == '-' || *p == '+')
        ++p;
      if (!digit(*p))
        return 0;
      while (digit(*p))
        ++p;
    }
    // strtod may report ERANGE for representable subnormals. Reject only
    // overflow and nonzero decimal values rounded all the way to zero.
    errno = 0;
    double n = strtod(start, &end);
    if ((errno && (errno != ERANGE || fabs(n) > DBL_MIN)) || end != p || !isfinite(n) ||
        (n == 0 && nonzero) || !pack_float(type->bits, n, out))
      return 0;
  } else {
    errno = 0;
    uintmax_t magnitude = strtoumax(digits, &end, 10);
    if (errno || end != p || magnitude > UINT64_MAX ||
        (negative && magnitude > UINT64_C(1) << 63))
      return 0;
    if (type->kind == FLOATING) {
      // Round integer tokens directly to the target precision. An
      // intermediate binary64 can move a large integer onto a binary32 tie.
      double n = type->bits == 32 ? (float)magnitude : (double)magnitude;
      if (!pack_float(type->bits, negative ? -n : n, out))
        return 0;
    } else {
      if ((type->kind == UNSIGNED_INTEGER && negative && magnitude) ||
          (type->kind == INTEGER && !negative && magnitude > INT64_MAX))
        return 0;
      uint64_t word = negative ? UINT64_C(0) - magnitude : magnitude;
      memcpy(out, &word, sizeof(word));
      if (!fits_integer(type, *out))
        return 0;
    }
  }
  *cursor = p;
  return 1;
}

static unsigned offset(const struct spec *type, unsigned i) {
  unsigned n = type->kind == RESULT;
  for (unsigned j = 0; j < i; ++j)
    if (type->parts[j])
      n += type->parts[j]->width;
  return n;
}

static int read_item(const struct spec *, const char **, int64_t *);

// Read one tree into at most 'remaining' rows. Object keys can arrive
// out of order. Move whole subtrees into field order after parsing them.
static unsigned read_tree(const struct spec *type, const char **cursor, int64_t *out,
                          unsigned remaining) {
  if (!remaining || !take(cursor, '{'))
    return 0;
  int tag = label(type, cursor);
  if (tag < 0 || !take(cursor, ':') || !take(cursor, '{'))
    return 0;
  const struct spec *arm = type->parts[tag];
  unsigned stride = type->width / type->bits, count = 1;
  unsigned starts[64];
  uint64_t seen = 0;
  out[0] = tag;
  for (unsigned i = 0; i < arm->count; ++i) {
    if (i && !take(cursor, ','))
      return 0;
    int key = label(arm, cursor);
    if (key < 0 || (seen & (UINT64_C(1) << key)) || !take(cursor, ':'))
      return 0;
    seen |= UINT64_C(1) << key;
    if (arm->parts[key]) {
      if (!read_item(arm->parts[key], cursor, out + arm->bits + offset(arm, (unsigned)key)))
        return 0;
    } else {
      starts[key] = count * stride;
      unsigned n = read_tree(type, cursor, out + starts[key], remaining - count);
      if (!n)
        return 0;
      count += n;
    }
  }
  if (!take(cursor, '}') || !take(cursor, '}'))
    return 0;
  if (type->bits > 1) {
    out[1] = count;
    int64_t ordered[64];
    unsigned next = 0;
    for (unsigned i = 0; i < arm->count; ++i)
      if (!arm->parts[i]) {
        unsigned n = (unsigned)out[starts[i] + 1] * stride;
        memcpy(ordered + next, out + starts[i], n * sizeof(*out));
        next += n;
      }
    memcpy(out + stride, ordered, next * sizeof(*out));
  }
  return count;
}

static int read_item(const struct spec *type, const char **cursor, int64_t *out) {
#ifdef GRAPHC_MEMORY_BYTES
  if (type->format)
    return read_owner(type, cursor, out);
#endif
  const char *p = skip(*cursor);
  switch (type->kind) {
  case INTEGER:
  case UNSIGNED_INTEGER:
  case FLOATING:
    return read_number(type, cursor, out);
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
  case VARIANT:
    return read_tree(type, cursor, out, type->bits) != 0;
  case ENUMERATION:
    *out = label(type, cursor);
    return *out >= 0;
  case STRING: {
    if (!take(cursor, '"'))
      return 0;
    unsigned n = 0;
    while (**cursor != '"') {
      unsigned c;
      if (n == type->count || !code_point(cursor, &c))
        return 0;
      out[++n] = c;
    }
    *out = n;
    ++*cursor;
    return 1;
  }
  case ARRAY:
  case VECTOR: {
    if (!take(cursor, '['))
      return 0;
    unsigned first = type->kind == VECTOR;
    unsigned n = 0;
    while (!take(cursor, ']')) {
      if (n == type->count || (n && !take(cursor, ',')) ||
          !read_item(type->parts[0], cursor, out + first + n * type->parts[0]->width))
        return 0;
      ++n;
    }
    if (first)
      *out = n;
    return first || n == type->count;
  }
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

static double unpack_float(unsigned bits, int64_t n) {
  if (bits == 32) {
    uint32_t word = (uint32_t)n;
    float f;
    memcpy(&f, &word, sizeof(f));
    return f;
  }
  double result;
  memcpy(&result, &n, sizeof(result));
  return result;
}

static int zero_words(const int64_t *words, unsigned count) {
  for (unsigned i = 0; i < count; ++i)
    if (words[i])
      return 0;
  return 1;
}

// Check the whole returned frame before printing any part of it. In
// particular, no result-supplied length may extend a read past its slots.
static int valid_item(const struct spec *, const int64_t *);

static unsigned valid_tree(const struct spec *type, const int64_t *words,
                           unsigned remaining) {
  if (!remaining || (uint64_t)words[0] >= type->count)
    return 0;
  const struct spec *arm = type->parts[words[0]];
  unsigned stride = type->width / type->bits, count = 1;
  unsigned header = 1 + (type->bits > 1), end = arm->bits + arm->width;
  if (!zero_words(words + header, arm->bits - header) ||
      !zero_words(words + end, stride - end))
    return 0;
  for (unsigned i = 0; i < arm->count; ++i) {
    if (arm->parts[i]) {
      if (!valid_item(arm->parts[i], words + arm->bits + offset(arm, i)))
        return 0;
    } else {
      unsigned n = valid_tree(type, words + count * stride, remaining - count);
      if (!n)
        return 0;
      count += n;
    }
  }
  return type->bits == 1 || words[1] == count ? count : 0;
}

static int valid_item(const struct spec *type, const int64_t *words) {
#ifdef GRAPHC_MEMORY_BYTES
  if (type->format)
    return collection_result(type, (uint64_t)*words, NULL);
#endif
  switch (type->kind) {
  case INTEGER:
  case UNSIGNED_INTEGER:
    return fits_integer(type, *words);
  case FLOATING: {
    if (type->bits == 32 && (uint64_t)*words > UINT32_MAX)
      return 0;
    double n = unpack_float(type->bits, *words);
    return isfinite(n) && (n != 0 || !*words);
  }
  case BOOLEAN:
    return (uint64_t)*words < 2;
  case VARIANT: {
    unsigned used = valid_tree(type, words, type->bits) * (type->width / type->bits);
    return used && zero_words(words + used, type->width - used);
  }
  case ENUMERATION:
    return (uint64_t)*words < type->count;
  case STRING:
  case VECTOR: {
    if ((uint64_t)*words > type->count)
      return 0;
    unsigned next = 1;
    for (unsigned i = 0; i < *words; ++i) {
      if (type->kind == STRING) {
        if (!scalar_value((uint64_t)words[next++]))
          return 0;
      } else {
        if (!valid_item(type->parts[0], words + next))
          return 0;
        next += type->parts[0]->width;
      }
    }
    return zero_words(words + next, type->width - next);
  }
  case RESULT: {
    if ((uint64_t)*words >= 2)
      return 0;
    unsigned active = *words ? 0 : 1, unused = 1 - active;
    return valid_item(type->parts[active], words + offset(type, active)) &&
           zero_words(words + offset(type, unused), type->parts[unused]->width);
  }
  case ARRAY:
  case RECORD:
    for (unsigned i = 0; i < type->count; ++i) {
      const struct spec *item = type->parts[type->kind == ARRAY ? 0 : i];
      if (!valid_item(item, words))
        return 0;
      words += item->width;
    }
    return 1;
  }
  return 0;
}

#if !defined(GRAPHC_MAX_OUTPUT) || defined(GRAPHC_NATIVE_RECORD)
// Propagate every formatting and stream error, including failures in
// recursively nested owners. The outer caller also flushes the stream.
static inline int write_point(FILE *out, unsigned c) {
  if (c < 32)
    return fprintf(out, "\\u%04x", c) >= 0;
  if (c < 128) {
    if ((c == '"' || c == '\\') && fputc('\\', out) == EOF)
      return 0;
    return fputc((int)c, out) != EOF;
  }
  unsigned extra = c < 0x800 ? 1 : c < 0x10000 ? 2 : 3;
  unsigned lead = extra == 1 ? 0xc0 : extra == 2 ? 0xe0 : 0xf0;
  if (fputc((int)(lead | (c >> (6 * extra))), out) == EOF)
    return 0;
  while (extra) {
    --extra;
    if (fputc((int)(0x80 | ((c >> (6 * extra)) & 0x3f)), out) == EOF)
      return 0;
  }
  return 1;
}

static int write_item(FILE *out, const struct spec *type, const int64_t *words) {
#ifdef GRAPHC_MEMORY_BYTES
  if (type->format)
    return collection_result(type, (uint64_t)*words, out);
#endif
  switch (type->kind) {
  case INTEGER:
    return fprintf(out, "%" PRId64, *words) >= 0;
  case UNSIGNED_INTEGER:
    return fprintf(out, "%" PRIu64, (uint64_t)*words) >= 0;
  case FLOATING: {
    char text[32];
    int n = snprintf(text, sizeof(text), "%.17g", unpack_float(type->bits, *words));
    return n > 0 && (size_t)n < sizeof text && fputs(text, out) != EOF &&
           (strpbrk(text, ".eE") || fputs(".0", out) != EOF);
  }
  case BOOLEAN:
    return fputs(*words ? "true" : "false", out) != EOF;
  case ENUMERATION:
    return fprintf(out, "\"%s\"", type->names[*words]) >= 0;
  case STRING:
    if (fputc('"', out) == EOF)
      return 0;
    for (unsigned i = 0; i < *words; ++i)
      if (!write_point(out, (unsigned)words[i + 1]))
        return 0;
    return fputc('"', out) != EOF;
  case ARRAY:
  case VECTOR: {
    unsigned count = type->count;
    if (type->kind == VECTOR)
      count = (unsigned)*words++;
    if (fputc('[', out) == EOF)
      return 0;
    for (unsigned i = 0; i < count; ++i)
      if ((i && fputc(',', out) == EOF) ||
          !write_item(out, type->parts[0], words + i * type->parts[0]->width))
        return 0;
    return fputc(']', out) != EOF;
  }
  case VARIANT: {
    const struct spec *arm = type->parts[*words];
    unsigned stride = type->width / type->bits, next = stride;
    if (fprintf(out, "{\"%s\":{", type->names[*words]) < 0)
      return 0;
    for (unsigned i = 0; i < arm->count; ++i) {
      if (fprintf(out, "%s\"%s\":", i ? "," : "", arm->names[i]) < 0)
        return 0;
      if (arm->parts[i]) {
        if (!write_item(out, arm->parts[i], words + arm->bits + offset(arm, i)))
          return 0;
      } else {
        if (!write_item(out, type, words + next))
          return 0;
        next += (unsigned)words[next + 1] * stride;
      }
    }
    return fputs("}}", out) != EOF;
  }
  case RECORD:
  case RESULT: {
    if (fputc('{', out) == EOF)
      return 0;
    unsigned fields = type->kind == RESULT ? 1 : type->count;
    for (unsigned i = 0; i < fields; ++i) {
      unsigned key = type->kind == RESULT ? (*words ? 0 : 1) : i;
      if ((i && fputc(',', out) == EOF) || fprintf(out, "\"%s\":", type->names[key]) < 0 ||
          !write_item(out, type->parts[key], words + offset(type, key)))
        return 0;
    }
    return fputc('}', out) != EOF;
  }
  }
  return 0;
}
#endif

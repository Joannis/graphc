// Launch-time options exist only inside this process. Keep the values out of
// the link document, the graph, worker frames, diagnostics and replay records.
static const char *granted_values[GRAPHC_OPTION_COUNT + 1];

const char *graphc_native_option(const char *name) {
  if (name)
    for (unsigned i = 0; i < GRAPHC_OPTION_COUNT; ++i)
      if (!strcmp(name, option_names[i]))
        return granted_values[i];
  return NULL;
}

#ifdef GRAPHC_TYPED_OPTIONS
#include <arpa/inet.h>

static int option_letter(char c) { return ('A' <= c && c <= 'Z') || ('a' <= c && c <= 'z'); }

static int option_digit(char c) { return '0' <= c && c <= '9'; }

static int option_hostname(const char *text, size_t size) {
  // ASCII DNS labels, with an optional final root dot.
  if (size && text[size - 1] == '.')
    --size;
  if (!size || size > 253)
    return 0;
  size_t label = 0;
  for (size_t i = 0; i < size; ++i) {
    char c = text[i];
    if (c == '.') {
      if (!label || text[i - 1] == '-')
        return 0;
      label = 0;
    } else {
      if (!option_letter(c) && !option_digit(c) && !(label && c == '-'))
        return 0;
      if (++label > 63)
        return 0;
    }
  }
  return label && text[size - 1] != '-';
}

static int option_matches(unsigned index, const char *value) {
  const char *kind = option_kinds[index];
  size_t n = strlen(value);
  if (!n)
    return 0;
  if (!strcmp(kind, "path"))
    return value[0] == '/' && n > 1 && n <= 4096;
  if (!strcmp(kind, "environment")) {
    if (n > 255 || option_digit(value[0]))
      return 0;
    for (size_t i = 0; i < n; ++i)
      if (!option_letter(value[i]) && !option_digit(value[i]) && value[i] != '_')
        return 0;
    return 1;
  }
  if (!strcmp(kind, "hostname"))
    return option_hostname(value, n);
  if (!strcmp(kind, "address")) {
    struct in6_addr v6;
    struct in_addr v4;
    return n < INET6_ADDRSTRLEN &&
           (inet_pton(AF_INET, value, &v4) == 1 || inet_pton(AF_INET6, value, &v6) == 1);
  }
  if (!strcmp(kind, "port")) {
    if (value[0] == '0' || n > 5)
      return 0;
    unsigned port = 0;
    for (size_t i = 0; i < n; ++i) {
      if (!option_digit(value[i]))
        return 0;
      port = port * 10 + (unsigned)(value[i] - '0');
    }
    return port <= 65535;
  }
  return 0;
}
#endif

static int authorize_options(int *argc, char **argv) {
  int next = 1;
#ifdef GRAPHC_TRANSPORT
  int transport_granted = 0;
#endif
  for (int i = 1; i < *argc; ++i) {
    if (!strcmp(argv[i], "--option")) {
      if (i + 2 >= *argc)
        goto denied;
      const char *name = argv[++i], *value = argv[++i];
      unsigned index = 0;
      while (index < GRAPHC_OPTION_COUNT && strcmp(name, option_names[index]))
        ++index;
      if (index == GRAPHC_OPTION_COUNT || granted_values[index])
        goto denied;
#ifdef GRAPHC_TYPED_OPTIONS
      if (!option_matches(index, value))
#else
      if (value[0] != '/' || !value[1] || strlen(value) > 4096)
#endif
        goto denied;
      granted_values[index] = value;
      continue;
    }
    if (!strcmp(argv[i], "--grant")) {
      if (i + 1 >= *argc)
        goto denied;
#ifdef GRAPHC_TRANSPORT
      if (!strcmp(argv[i + 1], GRAPHC_TRANSPORT_NAME)) {
        if (transport_granted)
          goto denied;
        transport_granted = 1;
        ++i;
        continue;
      }
#endif
#ifndef GRAPHC_NATIVE_COUNT
      goto denied;
#else
      argv[next++] = argv[i++];
#endif
    }
    argv[next++] = argv[i];
  }
  for (unsigned i = 0; i < GRAPHC_OPTION_COUNT; ++i)
    if (!granted_values[i])
      goto denied;
#ifdef GRAPHC_TRANSPORT
  if (!transport_granted)
    goto denied;
  const GCTransport *host = &graphc_transport;
  if (host->abi != GRAPHC_TRANSPORT_ABI || !host->library || !host->version ||
      strcmp(host->library, GRAPHC_TRANSPORT_LIBRARY) ||
      strcmp(host->version, GRAPHC_TRANSPORT_VERSION) || !host->configure || !host->destroy ||
      !host->open || !host->handshake || !host->read || !host->write || !host->pending ||
      !host->shutdown || !host->close) {
    gc_report(1, "{\"error\":\"transport_abi\"}\n");
    return 0;
  }
#endif
  *argc = next;
  argv[next] = NULL;
  return 1;
denied:
  gc_report(1, "{\"error\":\"capability_denied\",\"required\":\"one --grant NAME and "
#ifdef GRAPHC_TYPED_OPTIONS
               "--option NAME VALUE matching each declared grant and option\"}\n"
#else
               "--option NAME /absolute/path for each declared grant and option\"}\n"
#endif
  );
  return 0;
}

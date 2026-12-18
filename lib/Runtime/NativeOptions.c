// Launch-time paths exist only inside this process. Keep the values out of
// the link document, the graph, worker frames, diagnostics and replay records.
static const char *granted_paths[GRAPHC_OPTION_COUNT + 1];

const char *graphc_native_option(const char *name) {
  if (name)
    for (unsigned i = 0; i < GRAPHC_OPTION_COUNT; ++i)
      if (!strcmp(name, option_names[i]))
        return granted_paths[i];
  return NULL;
}

static int authorize_options(int *argc, char **argv) {
  int next = 1;
#ifdef GRAPHC_TRANSPORT
  int transport_granted = 0;
#endif
  for (int i = 1; i < *argc; ++i) {
    if (!strcmp(argv[i], "--option")) {
      if (i + 2 >= *argc)
        goto denied;
      const char *name = argv[++i], *path = argv[++i];
      unsigned index = 0;
      while (index < GRAPHC_OPTION_COUNT && strcmp(name, option_names[index]))
        ++index;
      if (index == GRAPHC_OPTION_COUNT || granted_paths[index] || path[0] != '/' ||
          !path[1] || strlen(path) > 4096)
        goto denied;
      granted_paths[index] = path;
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
    if (!granted_paths[i])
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
    fputs("{\"error\":\"transport_abi\"}\n", stderr);
    return 0;
  }
#endif
  *argc = next;
  argv[next] = NULL;
  return 1;
denied:
  fputs("{\"error\":\"capability_denied\",\"required\":\"one --grant NAME and "
        "--option NAME /absolute/path for each declared grant and option\"}\n",
        stderr);
  return 0;
}

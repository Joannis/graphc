#pragma once

#include "graphc/API/JSON.h"
#include <csignal>
#include <cstdio>
#include <iostream>

namespace graphc::console {
// Session loops can recover from bad requests. Continuing after a broken
// control stream could commit more work without delivering its receipts.
struct Failure : Error {
  using Error::Error;
};

inline bool read(std::string &line) {
  bool present = readFrame(std::cin, line);
  // A synchronized C++ stream can observe EOF on a stdio read error,
  // including after reading a syntactically complete prefix.
  if (std::cin.bad() || std::ferror(stdin))
    throw Failure("input", "failed to read stdin");
  return present;
}

[[nodiscard]] inline bool write(std::FILE *stream, std::string_view bytes) {
  // Install only on output. A standalone child launched by the CLI owns
  // its signal policy and inherits the launcher's original dispositions.
  static const bool configured = std::signal(SIGPIPE, SIG_IGN) != SIG_ERR;
  return configured &&
         (bytes.empty() ||
          std::fwrite(bytes.data(), 1, bytes.size(), stream) == bytes.size()) &&
         !std::fflush(stream) && !std::ferror(stream);
}

inline void output(std::string_view bytes) {
  if (!write(stdout, bytes))
    throw Failure("output", "failed to write stdout");
}
inline void reply(const Value &value) { output(json(value) + '\n'); }

// A diagnostic already accompanies a failing operation. Do not retry on
// the same stream or clear the primary failure when stderr is unavailable.
inline int report(const Value &value, int status) {
  if (!write(stderr, json(value) + '\n') && !status)
    return 1;
  return status;
}
} // namespace graphc::console

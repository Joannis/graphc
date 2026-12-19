#pragma once
#include "../Graph/Hasher.h"
#include "Process.h"
#include "graphc/Runtime/Runner.h"
#include <memory>

namespace graphc::detail {
class StreamExchange {
  StreamReader source;
  StreamResult result;
  std::unique_ptr<std::FILE, int (*)(std::FILE *)> writer{nullptr, &std::fclose};
  Hasher input{"input-bytes"}, output{"output-bytes"};
  std::string carry;
  bool eof = false, draining = false, complete = false;
  std::string next(Deadline);

public:
  const StreamOptions options;
  StreamExchange(StreamReader, StreamOptions);
  std::optional<std::string> accept(std::string_view, Deadline);
  StreamResult finish(MemoryReport);
};
} // namespace graphc::detail

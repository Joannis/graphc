#pragma once
#include "graphc/Graph/Value.h"
#include <functional>
#include <memory>

namespace graphc {
// A launch-only loopback endpoint. The wire exposes typed events and their
// own output. All generation control stays on the operator's stdin.
class LiveServer {
public:
  struct Options {
    std::string listen;
    unsigned clients = 0, ioMs = 0, drainMs = 0;
    bool take(int &index, int argc, char **argv);
  };
  using Dispatch = std::function<Value(const Value &)>;
  explicit LiveServer(Options options);
  ~LiveServer();
  Value initialState();
  int run(const Value &active, Dispatch control, Dispatch event);

private:
  struct Impl;
  std::unique_ptr<Impl> impl;
};
} // namespace graphc

#pragma once
#include "graphc/Graph/Value.h"
#include <functional>
#include <memory>

namespace graphc {
// Loopback only. Public requests and responses are filtered separately
// for each wire protocol. All service control stays on the operator's stdin.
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
  enum class Protocol { Events, Replica };
  Value run(Protocol protocol, const Value &active, Dispatch control, Dispatch event);

private:
  struct Impl;
  std::unique_ptr<Impl> impl;
};
} // namespace graphc

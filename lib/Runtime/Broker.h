#pragma once

#include "Process.h"
#include "Reply.h"

namespace graphc::detail {
// One budget and a single, ordered transcript per invocation (all cases).
class Broker {
public:
  using Resolve = std::function<std::string(NodeID, size_t)>;
  using Event = std::function<void(std::string_view)>;
  Broker(const Capabilities &, ExternalCalls, size_t cases, Resolve, Event);
  std::optional<std::string> accept(std::string_view bytes, Deadline,
                                    const std::atomic<bool> *cancel = nullptr);
  void finish(NodeID subject);

private:
  struct Endpoint {
    const CallInterface &interface;
    Digest key;
    const CapabilityGrants::Grant *grant;
    size_t remaining;
  };
  std::map<std::string, Endpoint> endpoints;
  ExternalCalls calls;
  size_t cases;
  Resolve resolve;
  Event event;
  size_t index = 0, lastCase = 0, bytes = 0;
  Object record;
  Array rows;
};
} // namespace graphc::detail

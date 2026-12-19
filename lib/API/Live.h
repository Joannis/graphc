#pragma once
#include "Internal.h"
#include "graphc/Graph/Journal.h"

namespace graphc::api {
struct LiveCode {
  Snapshot graph;
  NodeID entry;
  Signature sig;
  std::string branch;
  std::optional<NodeID> checker;
  std::optional<Digest> checkerBinding;
  Runner::ObjectPins pins;
  Digest digest;
  std::optional<NodeID> migration;
};

struct LiveInstance {
  std::shared_ptr<const LiveCode> code;
  Value state;
  uint64_t generation, sequence;
  std::string checkpoint{};
  std::optional<Digest> head{};
};

Object describeLive(std::string_view handle, const LiveInstance &live, bool verbose);
Journal::Record readCheckpoint(Journal &journal, const Value &args);
Value liveHistory(Journal &journal, const Value &args);
void publishLive(Journal &journal, LiveInstance &live, std::string_view operation,
                 const Value &receipt = {}, std::string_view bytes = {});
std::optional<Object> readReceipt(Journal &journal, const LiveInstance &live,
                                  const Value &args, std::map<Digest, Output> &outputs);
Object eventReceipt(const LiveInstance &live, const Value &args, const Value &action,
                    const Value &input);
} // namespace graphc::api

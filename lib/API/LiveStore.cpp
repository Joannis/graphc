#include "Live.h"
#include "graphc/Runtime/Input.h"

namespace graphc::api {
namespace {
constexpr auto Format = "graphc.live-checkpoint/1";

Object checkpointFields(const LiveInstance &live) {
  const auto &code = *live.code;
  Object fields{{"format", Format},
                {"id", code.entry.str()},
                {"generation", live.generation},
                {"sequence", live.sequence},
                {"commit", code.graph.id()},
                {"snapshot", code.graph.digest().hex()},
                {"branch", code.branch},
                {"code", code.digest.hex()},
                {"state", live.state}};
  if (code.checker)
    fields["state_check"] = code.checker->str();
  if (code.migration)
    fields["migration"] = code.migration->str();
  return fields;
}

void validate(const Journal::Record &record) {
  const auto &fields = record.payload;
  if (fields.at("format") != Format || fields.at("generation").integer() < 1 ||
      fields.at("sequence").integer() < 0 ||
      (fields.at("operation") == "step") != !record.request.empty())
    throw Error("journal_integrity", "invalid live checkpoint");
  if (!record.request.empty()) {
    auto &receipt = fields.at("receipt");
    for (auto key : {"generation", "sequence", "code"})
      if (receipt.at(key) != fields.at(key))
        throw Error("journal_integrity", "receipt counters or code changed");
    if (receipt.at("request_id") != record.request || receipt.at("sequence").integer() < 1)
      throw Error("journal_integrity", "receipt identity changed");
  }
}

Digest fingerprint(const Value &args, const Value &input) {
  return hash("live-event/1", encode(Array{args.at("event"), input}));
}
} // namespace

Journal::Record readCheckpoint(Journal &journal, const Value &args) {
  auto record = journal.head(text(args, "checkpoint"));
  if (!record)
    throw Error("checkpoint", "unknown checkpoint");
  validate(*record);
  if (auto *expected = args.find("if_head");
      expected && Digest::parse(expected->string()) != record->digest)
    throw Error("conflict", "checkpoint head changed");
  return std::move(*record);
}

Value liveHistory(Journal &journal, const Value &args) {
  auto name = text(args, "checkpoint");
  std::optional<int64_t> from;
  if (auto *start = args.find("from"))
    from = start->integer();
  auto limit = args.find("limit") ? args.at("limit").unsignedInteger() : 20;
  auto records = journal.history(name, from, limit);
  Array items;
  for (auto &row : records) {
    validate(row);
    Object summary{{"head", row.digest.hex()}, {"serial", row.serial}};
    if (row.previous)
      summary["previous"] = row.previous->hex();
    if (!row.request.empty())
      summary["request_id"] = row.request;
    for (auto key :
         {"operation", "sequence", "generation", "id", "code", "snapshot", "commit"})
      summary[key] = row.payload.at(key);
    items.emplace_back(std::move(summary));
  }
  Object result{{"format", Format}, {"checkpoint", name}, {"items", std::move(items)}};
  if (!records.empty() && records.back().serial > 1)
    result["next"] = records.back().serial - 1;
  return result;
}

void publishLive(Journal &journal, LiveInstance &live, std::string_view operation,
                 const Value &receipt, std::string_view bytes) {
  auto fields = checkpointFields(live);
  fields["operation"] = operation;
  std::string request;
  if (!receipt.isNull()) {
    request = text(receipt, "request_id");
    fields["receipt"] = receipt;
  }
  live.head = journal.publish(live.checkpoint, live.head, std::move(fields), request, bytes);
}

Object eventReceipt(const LiveInstance &live, const Value &args, const Value &action,
                    const Value &input) {
  Object data{{"code", live.code->digest.hex()},
              {"generation", live.generation},
              {"sequence", live.sequence},
              {"request_id", text(args, "request_id")},
              {"event_digest", fingerprint(args, input).hex()},
              {"action", action},
              {"captured", live.code->sig.effects.output}};
  if (!input.isNull())
    data["input"] = input;
  return data;
}

std::optional<Object> readReceipt(Journal &journal, const LiveInstance &live,
                                  const Value &args, std::map<Digest, Output> &outputs) {
  if (live.checkpoint.empty())
    throw Error("checkpoint", "the instance has no persistent checkpoint");
  if (args.find("input") && !args.find("event"))
    throw Error("field", "supply the event when comparing input");
  auto record = journal.receipt(live.checkpoint, text(args, "request_id"));
  if (!record)
    return {};
  validate(*record);
  const auto &receipt = record->payload.at("receipt");
  // A concurrent writer could have won the same request ID since the
  // instance was inspected. Never combine that receipt with stale state.
  if (!journal.current(live.checkpoint, *live.head))
    throw Error("conflict", "checkpoint changed during receipt lookup");
  if (args.find("event")) {
    Value input;
    if (auto *bytes = args.find("input"))
      input = Input::parse(*bytes).identity();
    if (receipt.at("event_digest") != fingerprint(args, input).hex())
      throw Error("conflict", "the request ID was committed with different input");
  }
  if (args.find("generation")) {
    auto generation = args.at("generation").unsignedInteger();
    auto sequence = args.at("sequence").unsignedInteger();
    bool original = generation == receipt.at("generation").unsignedInteger() &&
                    sequence == receipt.at("sequence").unsignedInteger() - 1;
    if (!original && (generation != live.generation || sequence != live.sequence))
      throw Error("conflict", "retry requires the original or current event counters");
  }
  auto result = describeLive(text(args, "instance"), live, false);
  result["replayed"] = true;
  result["receipt"] = receipt;
  result["receipt_head"] = record->digest.hex();
  result["action"] = receipt.at("action");
  if (auto *input = receipt.find("input"))
    result["input"] = *input;
  std::map<Digest, Output> staged;
  if (receipt.at("captured").boolean()) {
    Output output(std::move(record->attachment));
    result["output"] = output.page(0, 4096);
    auto digest = output.digest();
    staged.emplace(digest, std::move(output));
  }
  outputs.swap(staged);
  return result;
}
} // namespace graphc::api

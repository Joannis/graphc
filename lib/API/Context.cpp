#include "Internal.h"
#include "graphc/API/JSON.h"
#include <algorithm>
#include <charconv>

namespace graphc {
namespace {
constexpr size_t MinimumBudget = 768;
constexpr size_t MaximumBudget = 12000;
constexpr size_t SubjectLimit = 6;
constexpr size_t PageLimit = 8;

size_t transportBytes(Object &result) {
  result["accounted"] = 0;
  size_t charged = 0;
  for (;;) {
    auto content = Array{Object{{"type", "text"}, {"text", json(result)}}};
    size_t actual = json(Object{{"content", std::move(content)},
                                {"structuredContent", result},
                                {"isError", false}})
                        .size() +
                    128;
    if (actual == charged)
      return charged;
    result["accounted"] = charged = actual;
  }
}

struct Row {
  Value data;
  bool required;
};

Object selectFields(const Value &source, std::initializer_list<std::string_view> keys) {
  Object selected;
  for (auto key : keys)
    if (auto *value = source.find(key))
      selected.emplace(key, *value);
  return selected;
}

std::string cursorFor(std::string_view identity, size_t offset) {
  auto suffix = std::to_string(offset);
  auto tag = hash("context-offset/1", encode(Array{identity, suffix})).hex();
  return suffix + "." + tag.substr(0, 24);
}

size_t cursorOffset(const Value &cursor, std::string_view identity, size_t count) {
  auto &value = cursor.string();
  auto separator = value.find('.');
  if (separator == std::string::npos)
    throw Error("conflict", "invalid context continuation");
  size_t offset = 0;
  auto [end, error] = std::from_chars(value.data(), value.data() + separator, offset);
  if (error != std::errc{} || end != value.data() + separator || offset >= count ||
      value != cursorFor(identity, offset))
    throw Error("conflict", "context request, continuation or evidence changed");
  return offset;
}
} // namespace

Value Session::context(const Value &args) {
  const size_t budget = args.at("budget").unsignedInteger();
  if (budget < MinimumBudget || budget > MaximumBudget)
    throw Error("range", "context budget must be 768..12000");
  const auto &task = args.at("task").string();
  const auto &tokenizer = args.at("tokenizer").string();
  if (task.empty() || task.size() > 512 || tokenizer.empty() || tokenizer.size() > 48)
    throw Error("limit", "expected a task of 1..512 bytes and tokenizer of 1..48 bytes");
  auto snapshot = view(args);
  Object scope{{"snapshot", snapshot.id()}};
  auto request = [&](std::string_view op, Object fields = {}) {
    fields.insert(scope.begin(), scope.end());
    return call(op, fields);
  };
  std::set<std::string> subjects;
  size_t sourceOmissions = 0;
  if (auto *ids = args.find("ids")) {
    if (ids->array().size() > SubjectLimit)
      throw Error("limit", "at most six context subjects");
    for (const auto &id : ids->array())
      subjects.insert(NodeID::parse(id.string()).str());
  } else {
    auto search = request("graph.search", {{"text", task}, {"limit", SubjectLimit}});
    for (const auto &row : search.at("items").array())
      subjects.insert(row.at("id").string());
    sourceOmissions = search.at("total").unsignedInteger() - subjects.size();
  }

  std::vector<Row> rows;
  auto add = [&](std::string_view kind, Object data, bool required = false) {
    data["kind"] = kind;
    rows.push_back({std::move(data), required});
  };
  auto rules = call("graph.requirements", Object{{"limit", 100}});
  add("policy",
      selectFields(rules,
                   {"format", "require", "policy", "policy_digest", "public_interface"}),
      true);
  // Read every launch rule. A rule for an unselected function may still
  // constrain its transitive callers or the requested publication.
  for (size_t offset = 0;;) {
    for (const auto &rule : rules.at("items").array())
      add("rule", rule.object(), true);
    auto *next = rules.find("next");
    if (!next)
      break;
    offset = next->unsignedInteger();
    if (offset >= 4096)
      throw Error("limit", "inspect large launch policies with graph.requirements");
    rules = call("graph.requirements", Object{{"offset", offset}, {"limit", 100}});
  }

  for (const auto &subject : subjects) {
    const auto &node = snapshot.at(NodeID::parse(subject));
    auto subjectRow = request("graph.query", {{"id", subject}, {"fields", Array{}}});
    add("subject", selectFields(subjectRow, {"id", "name", "revision"}), true);
    if (node.kind == NodeKind::Function) {
      auto interface = request(
          "graph.query",
          {{"id", subject},
           {"fields", Array{"resolved_interface", "effects", "resolved_capabilities"}}});
      add("interface",
          selectFields(interface,
                       {"id", "resolved_interface", "effects", "resolved_capabilities"}),
          true);
    }
    for (auto edge : snapshot.incoming(node.id)) {
      const auto &attachment = snapshot.at(edge.target);
      if (attachment.kind != NodeKind::Contract)
        continue;
      auto row = request("graph.query", {{"id", attachment.id.str()},
                                         {"fields", Array{"contract", "subject"}}});
      add("contract", selectFields(row, {"id", "name", "revision", "contract", "subject"}),
          true);
      if (rows.size() > 8192)
        throw Error("limit", "narrow the context subjects to inspect attached contracts");
    }
  }

  if (!subjects.empty() && options.tools.includes("graph.work")) {
    Array functions;
    for (const auto &subject : subjects) {
      auto id = NodeID::parse(subject);
      if (snapshot.at(id).kind == NodeKind::Function)
        functions.emplace_back(subject);
    }
    if (!functions.empty()) {
      try {
        auto work = request("graph.work", {{"ids", std::move(functions)}});
        for (const auto &item : work.at("items").array())
          if (item.find("owner"))
            add("assignment", selectFields(item, {"id", "owner", "claim_base"}));
      } catch (const Error &error) {
        if (error.code != "claim_scope" && error.code != "limit")
          throw;
      }
    }
  }

  for (const auto &subject : subjects) {
    for (const auto &[operation, kind] : {std::pair{"graph.impact", "impact"},
                                          {"graph.dependencies", "dependency"},
                                          {"graph.evidence", "evidence"}}) {
      const auto &node = snapshot.at(NodeID::parse(subject));
      if (std::string_view(operation) == "graph.evidence" &&
          node.kind != NodeKind::Function && !api::obligation(node.kind) &&
          !TypeDefinition::accepts(node) && !Constant::accepts(node))
        continue;
      auto report = request(operation, {{"id", subject}, {"limit", PageLimit}});
      const auto &items = report.at("items").array();
      sourceOmissions += report.at("total").unsignedInteger() - items.size();
      for (const auto &item : items)
        add(kind, selectFields(item, {"id", "target", "name", "depth", "via", "status",
                                      "obligation", "subject", "method", "reusable", "reason",
                                      "diagnostic", "key"}));
    }
    const auto &node = snapshot.at(NodeID::parse(subject));
    if (node.kind != NodeKind::Function)
      continue;
    auto metadata = request("graph.query", {{"id", subject}, {"fields", Array{"metadata"}}});
    const auto &values = metadata.at("metadata");
    for (auto key : {"owner", "purpose", "failed_approaches"})
      if (auto *value = values.find(key))
        add(key, Object{{"id", subject}, {"value", *value}});
    if (api::flag(args, "include_bodies")) {
      auto body = request("graph.query", {{"id", subject}, {"fields", Array{"body"}}});
      add("body", selectFields(body, {"id", "body"}));
    }
  }

  if (const auto *attempt = args.find("attempt")) {
    auto experiment =
        call("graph.experiment", Object{{"action", "status"}, {"attempt", *attempt}});
    const auto &binding = experiment.at("binding");
    if (binding.at("commit") != snapshot.id() ||
        binding.at("snapshot") != snapshot.digest().hex())
      throw Error("conflict", "experiment observation belongs to another snapshot");
    auto row = selectFields(experiment, {"attempt", "status"});
    row["id"] = binding.at("id");
    if (auto *evidence = experiment.find("evidence")) {
      if (auto *reason = evidence->find("reason"))
        row["reason"] = *reason;
      if (auto *windows = evidence->find("observations"))
        for (const auto &window : windows->array()) {
          if (auto *profile = window.find("profile"))
            for (const auto &measurement : profile->at("measurements").array())
              add("measurement",
                  selectFields(measurement, {"source", "median_ns", "samples_ns"}));
        }
    }
    add("experiment", std::move(row));
  }

  // Include all returned row values so a changing cache or different tool
  // visibility cannot silently move an earlier continuation to another list.
  auto fingerprint = args.object();
  fingerprint.erase("cursor");
  fingerprint.erase("budget");
  Array identities;
  for (const auto &row : rows)
    identities.emplace_back(hash("context-row/1", encode(row.data)).hex());
  if (!contextSalt)
    contextSalt = NodeID::random();
  auto identity =
      hash("context-cursor/1", encode(Array{contextSalt->str(), snapshot.digest().hex(),
                                            fingerprint, identities, sourceOmissions}))
          .hex();
  size_t first =
      args.find("cursor") ? cursorOffset(args.at("cursor"), identity, rows.size()) : 0;
  size_t required = std::ranges::count_if(rows, [](const Row &row) { return row.required; });
  Object result{{"format", "graphc.context/1"},
                {"snapshot", snapshot.id()},
                {"accounting", "utf8_bytes_mcp"},
                {"tokenizer", "unavailable"},
                {"items", Array{}}};
  auto annotate = [&](size_t end) {
    result["required_remaining"] = required > end ? required - end : 0;
    result["omitted"] = rows.size() - end + sourceOmissions;
    result["source_omissions"] = sourceOmissions;
    result["status"] = end == rows.size() ? "complete" : end == first ? "blocked" : "partial";
    if (end < rows.size())
      result["next"] = cursorFor(identity, end);
    else
      result.erase("next");
  };
  auto &items = std::get<Array>(result.at("items").data);
  size_t end = first;
  annotate(end);
  while (end < rows.size()) {
    items.push_back(rows[end].data);
    annotate(end + 1);
    if (transportBytes(result) > budget) {
      items.pop_back();
      break;
    }
    ++end;
  }
  annotate(end);
  if (transportBytes(result) > budget)
    throw Error("range", "budget cannot hold the context envelope");
  return result;
}
} // namespace graphc

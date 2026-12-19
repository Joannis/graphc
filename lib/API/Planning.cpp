#include "../Verification/Sampling.h"
#include "Composition.h"
#include "Inference.h"
#include <algorithm>
#include <limits>

namespace graphc::api::stdlib {
namespace {
using construction::Example;
struct Goal {
  Signature sig;
  Value pre, post;
  Example sample;
  // A single, typed operation from the failed dataflow step. Arbitrary
  // postconditions are never spliced into an executable body.
  Value primitive;

  void validate() const {
    construction::scalarDomain(sig);
    if (sample.args.size() != sig.parameters.size())
      throw Error("planning", "example arity mismatch");
    for (size_t i = 0; i < sample.args.size(); ++i)
      sig.parameters[i].validate(sample.args[i]);
    sig.result.validate(sample.expected);
    size_t steps = 8192;
    auto domain = checkPredicate(pre, sig, false);
    auto law = checkPostcondition(post, sig);
    if (!detail::evaluateGround(domain, sample.args, {}, {}, steps).boolean())
      throw Error("planning", "example outside the requested domain");
    if (!detail::evaluateGround(law, sample.args, sample.expected, {}, steps).boolean())
      throw Error("planning", "example contradicts the requested postcondition");
  }
};

Signature signature(const Value &params, const Value &output) {
  return Signature::parse(Object{{"params", params}, {"result", output}});
}

Goal root(const Value &request) {
  if (!request.find("params") || !request.find("output") || !request.find("ensures") ||
      request.at("ensures") == true)
    throw Error("planning", "synthesis requires a concrete signature and a result relation");
  auto *test = request.find("test");
  if (!test || test->object().size() != 2 || !test->find("expected") || !test->find("args"))
    throw Error("planning", "supply one root example with args and expected");
  Goal goal{signature(request.at("params"), request.at("output")),
            request.find("requires") ? request.at("requires") : Value(true),
            request.at("ensures"),
            {test->at("args").array(), test->at("expected")},
            {}};
  goal.validate();
  return goal;
}

// Follow the planner's inferred schedule up to its precise failed edge.
// The root example gives local oracles, including intermediate results. A
// generated leaf must also be correct on its entire formal domain.
Goal gap(const Value &request, const Goal &goal, size_t missing) {
  auto inferred = inferDataflow(request);
  if (!inferred || missing >= inferred->size())
    throw Error("planning", "missing step has no independently derived relation");
  auto fields = request.object();
  fields["steps"] = *inferred;
  library::Flow flow(fields);
  Array results;
  size_t budget = 8192;
  for (size_t i = 0; i <= missing; ++i) {
    auto &step = inferred->at(i);
    auto &post = step.at("ensures");
    auto &term = post.array()[2];
    auto &tag = term.array()[0];
    bool predicate = tag == "lt" || tag == "le" || tag == "gt" || tag == "ge" ||
                     tag == "eq" || tag == "ne" || tag == "and" || tag == "or";
    auto sig = signature(flow.argumentTypes(step), predicate ? "bool" : "i64");
    Array args;
    for (auto &ref : step.at("args").array()) {
      auto &parts = ref.array();
      if (parts.front() == "literal")
        args.push_back(parts[2]);
      else {
        auto &values = parts.front() == "arg" ? goal.sample.args : results;
        auto at = parts.at(1).unsignedInteger();
        if (at >= values.size())
          throw Error("planning", "invalid dataflow reference");
        args.push_back(values[at]);
      }
    }
    auto typed = checkPostcondition(post, sig);
    auto actual = detail::evaluateGround(typed.inputs.at(1), args, {}, {}, budget);
    if (i == missing) {
      Value domain = true;
      if (tag == "div" || tag == "rem") {
        Value x = Array{"arg", 0}, y = Array{"arg", 1};
        domain = Array{"and", Array{"ne", y, 0},
                       Array{"or", Array{"ne", x, std::numeric_limits<int64_t>::min()},
                             Array{"ne", y, -1}}};
      }
      return {sig, domain, post, {args, actual}, term};
    }
    results.push_back(actual);
    flow.append(step, {}, sig);
  }
  throw Error("planning", "unreachable step");
}

struct Planner {
  Catalog &parent;
  Transaction draft;
  Value request;
  size_t limit, candidates, attempts;
  Array trace, generated, changes;
  std::set<std::string> explored;

  Planner(Catalog &catalog, const Value &raw)
      : parent(catalog), draft(catalog.store.scratch(catalog.engine.view())) {
    auto fields = raw.object();
    const auto &options = raw.find("construction") ? raw.at("construction") : Value(Object{});
    for (auto &[key, value] : options.object())
      if (key != "max_generated" && key != "attempts" && key != "candidates")
        throw Error("field", "unknown construction option: " + key);
    limit = options.find("max_generated") ? options.at("max_generated").unsignedInteger() : 3;
    if (limit > 6)
      throw Error("range", "max_generated must be 0..6");
    candidates = construction::bound(options, "candidates", 96, 512);
    attempts = construction::bound(options, "attempts", 12, 64);
    fields.erase("construction");
    request = std::move(fields);
  }

  // Account for actual query work across all detached trials and keep the
  // execution reports of successful wrapper plans separately.
  struct Round {
    Catalog &parent;
    Catalog local;
    Round(Catalog &parent, Transaction &draft)
        : parent(parent), local(parent.store, parent.options, draft.preview(), &draft) {}
    ~Round() { parent.engine.includeStatistics(local.engine); }
  };

  void stage(const Array &batch) {
    if (batch.empty())
      return;
    if (changes.size() + batch.size() > 256)
      throw Error("planning", "plan exceeds one reviewed batch");
    stageProposal(draft, batch);
    changes.insert(changes.end(), batch.begin(), batch.end());
  }

  Object compose() {
    Round round(parent, draft);
    auto result = round.local.run("stdlib.compose", Object{{"request", request}}).object();
    for (auto &[triple, worker] : round.local.cross)
      parent.onTarget(Target::forTriple(triple, parent.options.target.optimization))
          .includeStatistics(*worker);
    return result;
  }

  Object finish(Object result) {
    result["planning"] = Object{
        {"format", "graphc.plan/1"},
        {"rounds", trace},
        {"generated", generated},
        {"proposed_bodies", result.at("status") == "compatible" ? generated.size() : 0},
        {"candidates_remaining", candidates},
        {"attempts_remaining", attempts}};
    return result;
  }

  Object accept(Object plan) {
    if (plan.at("compatibility_scope") != "checked_contract" ||
        !plan.at("obligations").array().empty())
      return blocked("outstanding_obligations",
                     Object{{"scope", plan.at("compatibility_scope")},
                            {"open", plan.at("obligations")}});
    stage(plan.at("changes").array());
    Round round(parent, draft);
    auto &options = parent.options;
    auto report = verify(round.local.engine, options.policy, options.jobs);
    if (!report.ok()) {
      if (!report.diagnostics.empty())
        return blocked("plan_policy", report.diagnostics.front());
      for (auto &e : report.evidence)
        if (e.status != Status::Passed && e.status != Status::Proven)
          return blocked("plan_policy", Object{{"status", name(e.status)},
                                               {"obligation", e.obligation.str()}});
      return blocked("plan_policy");
    }
    plan["changes"] = changes;
    plan["candidate"] = round.local.engine.view().digest().hex();
    if (!changes.empty()) {
      plan["authority"] = "specification";
      plan["authorized"] = parent.options.access == Access::Specification;
    }
    return plan;
  }

  Object synthesize(const Goal &goal) {
    if (!attempts || !candidates || generated.size() >= limit)
      return blocked("construction_limit");
    auto key = hash("construction/goal/1",
                    encode(Array{goal.sig.description(), goal.pre, goal.post}))
                   .hex();
    if (!explored.insert(key).second)
      return blocked("ineligible_generated_step", key);
    auto subject = NodeID::named("construction/subject/1/" + key);
    if (draft.find(subject))
      return blocked("existing_generated_subject", subject.str());
    // Analyze the relation independent of any proposed implementation.
    // The scratch signature carrier is never staged or executed.
    auto scratch = draft.fork();
    scratch.putExact(makeFunction(subject, goal.sig, goal.sample.expected));
    Round relation(parent, scratch);
    auto artifact = relation.local.engine.run(
        "spec_adequacy", subject, Object{{"requires", goal.pre}, {"ensures", goal.post}});
    auto adequacy = decode(artifact.bytes);
    if (adequacy.at("status") != "determinate")
      return blocked("specification_adequacy", std::move(adequacy));
    auto contract = makeContract(NodeID::named("construction/law/1/" + key), subject,
                                 goal.pre, goal.post);
    auto test = makeTest(NodeID::named("construction/test/1/" + key), subject,
                         goal.sample.args, goal.sample.expected);
    checkTest(test.id, test.payload, goal.sig);
    Array templates;
    if (!goal.primitive.isNull())
      templates.push_back(goal.primitive);
    else
      templates = construction::models(goal.sig, {goal.sample});
    Round trial(parent, draft);
    auto &engine = trial.local.engine;
    construction::Search search(parent.store, engine, parent.options, subject,
                                Object{{"candidates", candidates}, {"attempts", attempts}});
    for (auto &body : templates) {
      auto fn = makeFunction(subject, goal.sig, body);
      if (search.propose({creation(fn), creation(contract), creation(test)}) ||
          search.exhausted())
        break;
    }
    auto found = search.response("unresolved");
    Value effort = found.at("search");
    attempts -= effort.at("verification_attempts").unsignedInteger();
    candidates -= effort.at("inspected").unsignedInteger();
    if (found.at("status") != "verified")
      return blocked("unresolved_implementation", std::move(found));
    stage(found.at("changes").array());
    Round promote(parent, draft);
    auto description = Object{{"key", "constructed.c" + key.substr(0, 32)},
                              {"description", "Locally synthesized pure scalar operation"}};
    auto registration = promote.local.propose(
        Object{{"subject", subject.str()}, {"description", description}});
    if (!registration.at("accepted").boolean())
      return blocked("registration_rejected", registration.at("obligations"));
    stage(registration.at("changes").array());
    generated.emplace_back(Object{{"subject", subject.str()},
                                  {"contract", contract.id.str()},
                                  {"test", test.id.str()},
                                  {"requires", goal.pre},
                                  {"ensures", goal.post},
                                  {"evidence", found.at("evidence")},
                                  {"adequacy", artifact.output.hex()},
                                  {"search", effort},
                                  {"witnesses", found.at("witnesses")}});
    return {};
  }

  Object run() {
    if (!parent.draft && !request.find("resolution"))
      throw Error("view", "construction requires a branch or transaction");
    std::optional<Goal> base;
    for (;;) {
      auto plan = compose();
      Object step{{"status", plan.at("status")}};
      if (plan.contains("strategy"))
        step["strategy"] = plan.at("strategy");
      if (plan.at("status") == "compatible") {
        trace.emplace_back(std::move(step));
        return finish(accept(std::move(plan)));
      }
      auto &open = plan.at("obligations").array();
      if (open.empty())
        return finish(blocked("unresolved_plan"));
      auto &reason = open.front();
      auto code = text(reason, "code");
      step["reason"] = code;
      if (code == "no_compatible_step")
        step["step"] = reason.at("detail").at("step");
      trace.emplace_back(std::move(step));
      if (plan.at("status") == "conditional")
        return finish(blocked("additional_precondition", open, "conditional"));
      if (!limit || (code != "no_compatible_step" && code != "no_verified_composition" &&
                     code != "unsatisfied_selection"))
        return finish(std::move(plan));
      for (auto key :
           {"id", "capability", "generic", "bindings", "via", "goals", "partition", "steps",
            "resolution", "external", "trust_external", "required_effects", "recovery"})
        if (request.find(key))
          return finish(std::move(plan));
      auto normalized = normalize(request, "compose");
      auto target = targetFor(parent.options.target, normalized);
      if (!target || !target->isNative())
        return finish(std::move(plan));
      if (!base)
        base = root(normalized);
      auto task =
          code == "no_compatible_step"
              ? gap(normalized, *base, reason.at("detail").at("step").unsignedInteger())
              : *base;
      auto failure = synthesize(task);
      if (!failure.empty()) {
        failure["selection_obligations"] = open;
        return finish(std::move(failure));
      }
    }
  }
};
} // namespace

Value Catalog::plan(const Value &request) {
  Planner planner(*this, request);
  try {
    return planner.run();
  } catch (const Error &e) {
    if (e.code != "planning" && e.code != "unsupported" && e.code != "predicate" &&
        !e.code.starts_with("predicate_"))
      throw;
    return planner.finish(blocked("planning", diagnostic(e)));
  }
}
} // namespace graphc::api::stdlib

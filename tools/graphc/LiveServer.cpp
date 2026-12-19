#include "LiveServer.h"
#include "../../lib/Runtime/HostProcess.h"
#include "Console.h"
#include "graphc/API/JSON.h"
#include "graphc/Verification/Verification.h"
#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <csignal>
#include <fcntl.h>
#include <future>
#include <iostream>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace graphc {
namespace {
using Clock = std::chrono::steady_clock;
using Ms = std::chrono::milliseconds;
using Time = Clock::time_point;
constexpr size_t MaxEvent = 65536, MaxReply = 1024 * 1024, MaxControl = 1024 * 1024;
static_assert(std::atomic<bool>::is_always_lock_free);
std::atomic<bool> ending = false, reload = false;
void onSignal(int code) {
  if (code == SIGHUP)
    reload = true;
  else
    ending = true;
}
unsigned number(std::string_view text, unsigned min, unsigned max) {
  unsigned n = 0;
  auto end = text.data() + text.size();
  auto result = std::from_chars(text.data(), end, n);
  if (result.ec != std::errc{} || result.ptr != end || n < min || n > max)
    throw Error("usage", "listener expects a number in " + std::to_string(min) + ".." +
                             std::to_string(max));
  return n;
}
struct Descriptor : detail::posix::Descriptor {
  using detail::posix::Descriptor::Descriptor;
  void reset() {
    if (finish())
      throw Error("listen", "cannot close live socket");
  }
  void configure() const {
    int flags = fcntl(fd, F_GETFL);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0 ||
        fcntl(fd, F_SETFD, FD_CLOEXEC) < 0)
      throw Error("listen", "cannot configure live socket");
  }
};
bool transient() { return errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK; }
struct Peer {
  Descriptor socket;
  std::string incoming, outgoing;
  size_t sent = 0;
  Time deadline;
  explicit Peer(Descriptor fd, Time deadline) : socket(std::move(fd)), deadline(deadline) {
    socket.configure();
  }
};
std::string popFrame(std::string &buffer) {
  auto end = buffer.find('\n');
  auto line = buffer.substr(0, end);
  buffer.erase(0, end + 1);
  return line;
}
Object problem(std::string_view code) { return {{"ok", false}, {"error", code}}; }

// No peer input is passed to the privileged control callback. Expose only
// the action and the committed event counters, never server control handles,
// private state, graph diagnostics, compilation statistics or unrelated bytes.
Value submitEvent(const LiveServer::Dispatch &event, const Value &request) {
  if (!request.find("event") ||
      request.object().size() != 1u + bool(request.find("request_id")) +
                                     bool(request.find("input")) +
                                     bool(request.find("offset")))
    throw Error("field", "expected an event");
  auto answer = event(request);
  if (answer.find("ok") && !answer.at("ok").boolean())
    return problem("rejected");
  auto &stamp = answer.find("receipt") ? answer.at("receipt") : answer;
  Object result{{"ok", true},
                {"action", answer.at("action")},
                {"generation", stamp.at("generation")},
                {"sequence", stamp.at("sequence")}};
  if (auto *key = stamp.find("request_id")) {
    result["request_id"] = *key;
    result["replayed"] = answer.at("replayed");
  }
  if (auto *output = answer.find("output"))
    result["output"] = *output;
  return result;
}

Value submitReplica(const LiveServer::Dispatch &invoke, const Value &request) {
  if (!request.find("decision") || !request.find("args") ||
      request.object().size() != 2u + bool(request.find("input")))
    throw Error("field", "expected a decision, args and optional input");
  auto answer = invoke(request);
  Object response{{"ok", true},
                  {"member", answer.at("member")},
                  {"decision", answer.at("decision")},
                  {"epoch", answer.at("epoch")},
                  {"result", answer.at("result")}};
  if (auto *output = answer.find("output"))
    response["output"] = *output;
  return response;
}
} // namespace

bool LiveServer::Options::take(int &index, int argc, char **argv) {
  std::string_view key(argv[index]);
  if (key != "--listen" && key != "--clients" && key != "--io-ms" && key != "--drain-ms")
    return false;
  if (++index >= argc || !*argv[index])
    throw Error("usage", "missing listener option value");
  if (key == "--listen" && listen.empty())
    listen = argv[index];
  else if (key == "--clients" && !clients)
    clients = number(argv[index], 1, 64);
  else if (key == "--io-ms" && !ioMs)
    ioMs = number(argv[index], 1, 60000);
  else if (key == "--drain-ms" && !drainMs)
    drainMs = number(argv[index], 1, 60000);
  else
    throw Error("usage", "duplicate listener option");
  return true;
}

struct LiveServer::Impl {
  Options options;
  Descriptor listener;
  uint16_t port = 0;
  std::string input;
  bool admin = true, paused = false;
  size_t accepted = 0, replies = 0, timeouts = 0, failed = 0, replayed = 0, processed = 0;
  std::vector<std::unique_ptr<Peer>> peers;
  size_t cursor = 0;
  std::optional<Time> drain;
  // Only one callback owns the session at a time, including control calls.
  // Slot zero denotes the operator. A disconnected peer's slot stays
  // reserved until its outstanding callback completes.
  std::optional<size_t> executing;
  std::future<Value> result;

  explicit Impl(Options opts)
      : options(std::move(opts)), listener(socket(AF_INET, SOCK_STREAM, 0)) {
    constexpr std::string_view prefix = "127.0.0.1:";
    if (!options.listen.starts_with(prefix))
      throw Error("usage", "expected explicit loopback grant --listen 127.0.0.1:PORT");
    unsigned requested =
        number(std::string_view(options.listen).substr(prefix.size()), 0, 65535);
    if (!options.ioMs)
      options.ioMs = 10000;
    if (!options.drainMs)
      options.drainMs = 5000;
    if (!options.clients)
      options.clients = 16;
    peers.resize(options.clients + 1);
    listener.configure();
    int yes = 1;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(requested);
    socklen_t size = sizeof(address);
    if (setsockopt(listener.fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes)) ||
        bind(listener.fd, reinterpret_cast<sockaddr *>(&address), size) ||
        getsockname(listener.fd, reinterpret_cast<sockaddr *>(&address), &size) ||
        size != sizeof address || address.sin_family != AF_INET || !address.sin_port ||
        listen(listener.fd, static_cast<int>(options.clients)))
      throw Error("listen", "cannot bind live service");
    port = ntohs(address.sin_port);
    struct sigaction action{};
    action.sa_handler = onSignal;
    if (sigemptyset(&action.sa_mask) || sigaction(SIGINT, &action, nullptr) ||
        sigaction(SIGTERM, &action, nullptr) || sigaction(SIGHUP, &action, nullptr) ||
        std::signal(SIGPIPE, SIG_IGN) == SIG_ERR)
      throw Error("listen", "cannot install live service handlers");
  }

  void readControl() {
    char bytes[4096];
    auto count = ::read(STDIN_FILENO, bytes, sizeof(bytes));
    if (count < 0 && transient())
      return;
    if (count < 0)
      throw Error("input", "cannot read live control stream");
    if (!count) {
      if (!input.empty())
        throw Error("input", "incomplete live control frame");
      admin = false;
      return;
    }
    input.append(bytes, static_cast<size_t>(count));
    if (input.size() > MaxControl && input.find('\n') > MaxControl)
      throw Error("limit", "live control frame exceeds 1 MiB");
  }

  Object metrics() const {
    return {{"clients", options.clients},
            {"io_ms", options.ioMs},
            {"drain_ms", options.drainMs},
            {"active",
             std::count_if(peers.begin(), peers.end(), [](auto &p) { return bool(p); })},
            {"accepted", accepted},
            {"replies", replies},
            {"timeouts", timeouts},
            {"failed", failed},
            {"processed", processed},
            {"replayed", replayed},
            {"paused", paused}};
  }

  static void retire(std::unique_ptr<Peer> &peer) {
    peer->socket.reset();
    peer.reset();
  }

  void shutdown() {
    if (drain)
      return;
    listener.reset();
    drain = Clock::now() + Ms(options.drainMs);
    for (size_t i = 1; i < peers.size(); ++i) {
      auto &p = peers[i];
      if (!p)
        continue;
      if (executing == i || !p->outgoing.empty())
        p->incoming.clear();
      else if (auto end = p->incoming.find('\n'); end != std::string::npos)
        p->incoming.resize(end + 1);
      else
        retire(p);
    }
  }

  void queue(Peer &peer, const Value &reply) {
    if (reply.at("ok").boolean()) {
      if (reply.find("replayed") && reply.at("replayed").boolean())
        ++replayed;
      else
        ++processed;
    } else
      ++failed;
    peer.outgoing = json(reply);
    if (peer.outgoing.size() > MaxReply)
      peer.outgoing = json(problem("reply_limit"));
    peer.outgoing.push_back('\n');
    peer.sent = 0;
    peer.deadline = Clock::now() + Ms(options.ioMs);
  }

  void finish() {
    if (!executing || result.wait_for(Ms(0)) != std::future_status::ready)
      return;
    size_t slot = *executing;
    executing.reset();
    auto response = result.get();
    if (!slot) {
      auto record = response.object();
      record["listener"] = metrics();
      console::reply(record);
    } else if (peers[slot])
      queue(*peers[slot], response);
  }

  void start(size_t slot, std::string line, const Dispatch &dispatch) {
    executing = slot;
    result =
        std::async(std::launch::async, [slot, line = std::move(line), dispatch]() -> Value {
          try {
            auto request = parseJSON(line);
            return dispatch(request);
          } catch (const Error &error) {
            return slot ? Value(problem(error.code)) : diagnostic(error);
          }
        });
  }

  void schedule(const Dispatch &control, const Dispatch &event) {
    if (executing)
      return;
    if (!drain && (reload || input.find('\n') != std::string::npos)) {
      if (reload.exchange(false)) {
        start(0, R"({"reload":{}})", control);
        return;
      }
      auto line = popFrame(input);
      try {
        auto data = parseJSON(line);
        if (data.object().size() == 1) {
          if (auto *v = data.find("pause")) {
            paused = v->boolean();
            console::reply(Object{{"ok", true}, {"listener", metrics()}});
            return;
          }
          if (data.find("drain") && data.at("drain").boolean()) {
            shutdown();
            return;
          }
        }
        start(0, std::move(line), control);
      } catch (const console::Failure &) {
        throw;
      } catch (const Error &error) {
        if (error.code == "listen")
          throw;
        console::reply(diagnostic(error));
      }
      return;
    }
    for (size_t n = 1; n < peers.size(); ++n) {
      auto index = (cursor + n - 1) % (peers.size() - 1) + 1;
      auto &p = peers[index];
      if (!p || !p->outgoing.empty() || p->incoming.find('\n') == std::string::npos)
        continue;
      auto line = popFrame(p->incoming);
      cursor = index;
      if (paused)
        queue(*p, problem("paused"));
      else
        start(index, std::move(line), event);
      return;
    }
  }

  void admit() {
    for (size_t i = 1; i < peers.size(); ++i) {
      if (peers[i] || executing == i)
        continue;
      auto fd = accept(listener.fd, nullptr, nullptr);
      if (fd < 0) {
        if (transient() || errno == ECONNABORTED)
          return;
        throw Error("listen", "cannot accept live client");
      }
      peers[i] = std::make_unique<Peer>(Descriptor(fd), Clock::now() + Ms(options.ioMs));
      ++accepted;
    }
  }

  void transfer(size_t i, short events) {
    auto &p = peers[i];
    if (!p || executing == i)
      return;
    if (events & (POLLERR | POLLNVAL)) {
      retire(p);
      return;
    }
    if (!p->outgoing.empty()) {
      if (!(events & POLLOUT)) {
        if (events & POLLHUP)
          retire(p);
        return;
      }
      auto count =
          ::send(p->socket.fd, p->outgoing.data() + p->sent, p->outgoing.size() - p->sent, 0);
      if (count < 0 && transient())
        return;
      if (count <= 0) {
        retire(p);
        return;
      }
      p->sent += static_cast<size_t>(count);
      if (p->sent == p->outgoing.size()) {
        ++replies;
        if (drain)
          retire(p);
        else {
          p->outgoing.clear();
          p->deadline = Clock::now() + Ms(options.ioMs);
        }
      }
      return;
    }
    if (!(events & (POLLIN | POLLHUP)))
      return;
    char data[8192];
    auto count = recv(p->socket.fd, data,
                      std::min(sizeof(data), MaxEvent + 1 - p->incoming.size()), 0);
    if (count < 0 && transient())
      return;
    if (count <= 0) {
      retire(p);
      return;
    }
    p->incoming.append(data, static_cast<size_t>(count));
    if (p->incoming.size() > MaxEvent && p->incoming.find('\n') == std::string::npos) {
      ++failed;
      retire(p);
    }
  }

  void serve(const Dispatch &control, const Dispatch &event) {
    for (;;) {
      if (ending)
        shutdown();
      finish();
      auto now = Clock::now();
      bool expired = drain && *drain <= now;
      for (size_t i = 1; i < peers.size(); ++i) {
        if (peers[i] && (expired || (executing != i && peers[i]->deadline <= now))) {
          ++timeouts;
          retire(peers[i]);
        }
      }
      schedule(control, event);
      if (drain && !executing && std::ranges::none_of(peers, [](auto &p) { return bool(p); }))
        break;
      // The session may be compiling, migrating or waiting for a worker.
      // Continue independent socket I/O while it owns a transition.
      std::vector<pollfd> pollers(peers.size() + 1, pollfd{-1, 0, 0});
      auto until = now + Ms(executing ? 2 : 100);
      if (drain && !expired)
        until = std::min(until, *drain);
      bool space = false;
      if (!drain) {
        if (input.find('\n') != std::string::npos) {
          if (!executing)
            until = now;
        } else if (admin)
          pollers.front() = {STDIN_FILENO, POLLIN, 0};
      }
      for (size_t i = 1; i < peers.size(); ++i) {
        if (executing == i)
          continue;
        auto &p = peers[i];
        if (!p) {
          space = true;
          continue;
        }
        until = std::min(until, p->deadline);
        if (!p->outgoing.empty())
          pollers[i] = {p->socket.fd, POLLOUT, 0};
        else if (p->incoming.find('\n') == std::string::npos)
          pollers[i] = {p->socket.fd, POLLIN, 0};
        else if (!executing)
          until = now;
      }
      if (!drain && space)
        pollers.back() = {listener.fd, POLLIN, 0};
      auto wait = std::max<int64_t>(0, std::chrono::ceil<Ms>(until - Clock::now()).count());
      int count = poll(pollers.data(), pollers.size(), static_cast<int>(wait));
      if (count < 0) {
        if (errno == EINTR)
          continue;
        throw Error("listen", "cannot poll live sockets");
      }
      if (ending && !drain)
        continue;
      if (pollers.front().revents)
        readControl();
      for (size_t i = 1; i < peers.size(); ++i)
        if (pollers[i].revents)
          transfer(i, pollers[i].revents);
      if (pollers.back().revents & (POLLERR | POLLHUP | POLLNVAL))
        throw Error("listen", "live listener unavailable");
      if (pollers.back().revents & POLLIN)
        admit();
    }
  }
};

LiveServer::LiveServer(Options options) : impl(std::make_unique<Impl>(std::move(options))) {}
LiveServer::~LiveServer() = default;
Value LiveServer::initialState() {
  while (impl->input.find('\n') == std::string::npos) {
    if (!impl->admin || ending)
      throw Error("usage", "provide a newline-terminated initial state or use --state");
    impl->readControl();
  }
  return parseJSON(popFrame(impl->input));
}
Value LiveServer::run(Protocol protocol, const Value &active, Dispatch control,
                      Dispatch event) {
  Object ready = active.object();
  ready["event"] = "listening";
  ready["format"] =
      protocol == Protocol::Replica ? "graphc.replica/1" : "graphc.live-listener/1";
  ready["host"] = "127.0.0.1";
  ready["port"] = impl->port;
  ready["listener"] = impl->metrics();
  console::reply(ready);
  try {
    auto submit = protocol == Protocol::Replica ? submitReplica : submitEvent;
    impl->serve(control, [submit, event = std::move(event)](const Value &request) {
      return submit(event, request);
    });
  } catch (...) {
    if (impl->result.valid())
      impl->result.wait();
    throw;
  }
  return Object{{"event", "drained"}, {"listener", impl->metrics()}};
}
} // namespace graphc

#pragma once
#include "core.hpp"
#include "titan.grpc.pb.h"
#include <chrono>
#include <grpcpp/grpcpp.h>
#include <set>
#include <sstream>
namespace titan {
using namespace std::chrono_literals;
using grpc::ClientContext;
using grpc::ServerContext;
using grpc::Status;
using grpc::StatusCode;
constexpr int max_frame = 40 * 1024 * 1024;
inline std::string env(const char *name, std::string fallback = "") {
  auto p = std::getenv(name);
  return p ? p : fallback;
}
inline std::vector<std::string> endpoints(const char *name) {
  std::istringstream in(env(name));
  std::string s;
  std::set<std::string> all;
  while (std::getline(in, s, ','))
    if (s.empty() || !all.insert(s).second)
      throw std::runtime_error(name);
  if (all.empty())
    throw std::runtime_error(name);
  return {all.begin(), all.end()};
}
inline const std::string &secret() {
  static auto key = env("TITAN_CLUSTER_KEY");
  if (key.size() < 16)
    throw std::runtime_error("set TITAN_CLUSTER_KEY (16+ bytes)");
  return key;
}
inline bool allowed(ServerContext *c) {
  auto &m = c->client_metadata();
  auto i = m.find("x-titan-key");
  return i != m.end() &&
         std::string(i->second.data(), i->second.size()) == secret();
}
inline Status denied() {
  return {StatusCode::PERMISSION_DENIED, "cluster authentication"};
}
inline void prepare(ClientContext &c, int ms = 1500) {
  c.set_deadline(std::chrono::system_clock::now() +
                 std::chrono::milliseconds(ms));
  c.AddMetadata("x-titan-key", secret());
}
inline auto channel(const std::string &addr) {
  grpc::ChannelArguments args;
  args.SetMaxReceiveMessageSize(max_frame);
  args.SetMaxSendMessageSize(max_frame);
  args.SetInt(GRPC_ARG_INITIAL_RECONNECT_BACKOFF_MS, 100);
  args.SetInt(GRPC_ARG_MIN_RECONNECT_BACKOFF_MS, 100);
  args.SetInt(GRPC_ARG_MAX_RECONNECT_BACKOFF_MS, 500);
  return grpc::CreateCustomChannel(addr, grpc::InsecureChannelCredentials(),
                                   args);
}
inline void serve(grpc::Service &svc) {
  secret();
  grpc::ServerBuilder b;
  b.AddListeningPort(env("LISTEN", "0.0.0.0:50051"),
                     grpc::InsecureServerCredentials());
  b.SetMaxReceiveMessageSize(max_frame);
  b.SetMaxSendMessageSize(max_frame);
  b.RegisterService(&svc);
  auto server = b.BuildAndStart();
  if (!server)
    throw std::runtime_error("bind failed");
  server->Wait();
}
} // namespace titan

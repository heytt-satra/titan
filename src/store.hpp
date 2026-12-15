#pragma once
#include "rpc.hpp"
#include <atomic>
#include <future>
#include <iostream>
#include <shared_mutex>
#include <thread>
namespace titan {
struct Error {
  int code;
  std::string reason;
};
inline void assign(Pair *p, const std::string &key, const std::string &value) {
  p->set_key(key);
  p->set_value(value);
}
inline Manifest parse(const std::string &bytes) {
  Manifest m;
  if (bytes.empty())
    throw Error{404, "NoSuchKey"};
  if (!m.ParseFromString(bytes) || m.version().empty())
    throw Error{503, "InvalidManifest"};
  return m;
}
class Catalog {
  std::vector<std::unique_ptr<Meta::Stub>> nodes;
  std::atomic<size_t> hint = 0;

public:
  Catalog() {
    for (auto &s : endpoints("META"))
      nodes.push_back(Meta::NewStub(channel(s)));
  }
  Result execute(const Txn &t) {
    auto start = hint.load();
    for (size_t i = 0; i < nodes.size(); i++) {
      auto j = (start + i) % nodes.size();
      ClientContext ctx;
      prepare(ctx, 2000);
      Result r;
      auto st = nodes[j]->Execute(&ctx, t, &r);
      if (st.ok()) {
        hint = j;
        return r;
      }
      if (st.error_code() == StatusCode::ABORTED)
        throw Error{412, "PreconditionFailed"};
      // A timeout may mask a committed mutation. Never submit it again
      // automatically.
      if (t.writes_size() &&
          st.error_message() != "leader quorum unavailable") {
        hint = (j + 1) % nodes.size();
        break;
      }
    }
    throw Error{503, "MetadataUnavailable"};
  }
  std::string get(const std::string &k) {
    Txn t;
    t.set_read(k);
    auto r = execute(t);
    return r.items_size() ? r.items(0).value() : "";
  }
};
class Store {
  using Stub = std::unique_ptr<Disk::Stub>;
  std::map<std::string, Stub> disks;
  std::vector<std::string> up;
  Ring ring{std::vector<std::string>{}};
  mutable std::shared_mutex membership;
  std::map<std::string, int> misses;
  const unsigned copies = std::stoul(env("REPLICAS", "3")),
                 quorum = std::stoul(env("WRITE_QUORUM", "2"));
  std::jthread worker, monitor;
  static std::string blob(const Manifest &m, int i) {
    return m.version() + "/" + std::to_string(i);
  }
  std::vector<std::string> placement(const Manifest &m) const {
    std::shared_lock lock(membership);
    return ring.place(m.version(), m.coded() ? 6 : m.copies());
  }
  void heartbeat() {
    std::vector<std::future<std::string>> jobs;
    for (auto &[name, d] : disks)
      jobs.emplace_back(std::async(std::launch::async, [n = name, p = d.get()] {
        ClientContext ctx;
        prepare(ctx, 300);
        Empty e;
        return p->Ping(&ctx, Empty{}, &e).ok() ? n : std::string{};
      }));
    std::vector<std::string> healthy;
    for (auto &job : jobs)
      healthy.push_back(job.get());
    std::unique_lock lock(membership);
    auto previous = up;
    size_t i = 0;
    for (auto &[name, _] : disks) {
      auto ok = !healthy[i++].empty();
      auto pos = std::find(up.begin(), up.end(), name);
      if (ok) {
        misses[name] = 0;
        if (pos == up.end())
          up.push_back(name);
      } else if (++misses[name] >= 2 && pos != up.end())
        up.erase(pos);
    }
    if (up != previous)
      ring = Ring(up);
    live = up.size();
  }
  bool put(const std::string &node, const Manifest &m, unsigned i,
           const Bytes &b, const std::string &sum) {
    Blob req;
    req.set_key(blob(m, i));
    req.set_data(b);
    req.set_checksum(sum);
    Empty e;
    ClientContext ctx;
    prepare(ctx, 3000);
    return disks.at(node)->Store(&ctx, req, &e).ok();
  }
  std::map<int, Bytes>
  fetch(const Manifest &m, std::set<std::pair<std::string, unsigned>> *valid) {
    std::vector<std::future<Blob>> jobs;
    for (auto &l : m.locations()) {
      jobs.push_back(std::async(std::launch::async, [this, &m, loc = l] {
        Blob b, req;
        req.set_key(blob(m, loc.index()));
        ClientContext ctx;
        prepare(ctx, 2000);
        if (disks.contains(loc.node()) &&
            disks.at(loc.node())->Fetch(&ctx, req, &b).ok()) {
          if (b.key() == req.key() && digest(b.data()) == loc.checksum())
            return b;
          ++damaged;
        }
        return Blob{};
      }));
    }
    std::map<int, Bytes> good;
    int i = 0;
    for (auto &job : jobs) {
      auto b = job.get();
      auto &l = m.locations(i++);
      if (b.key().empty())
        continue;
      if (valid)
        valid->emplace(l.node(), l.index());
      if (m.coded() || good.empty())
        good[l.index()] = std::move(*b.mutable_data());
    }
    return good;
  }
  void repair(const Pair &item) {
    auto m = parse(item.value());
    if (m.deleted())
      return;
    std::set<std::pair<std::string, unsigned>> valid;
    auto data = read(m, &valid);
    auto nodes = placement(m);
    if (nodes.size() < (m.coded() ? 6 : m.copies()))
      return;
    Parts parts;
    if (m.coded())
      parts = encode(data);
    auto updated = m;
    updated.clear_locations();
    for (unsigned i = 0; i < nodes.size(); i++) {
      auto &b = m.coded() ? parts[i] : data;
      auto sum = digest(b);
      if (!valid.contains({nodes[i], i})) {
        if (!put(nodes[i], m, i, b, sum))
          return;
        ++repaired;
      }
      auto *l = updated.add_locations();
      l->set_node(nodes[i]);
      l->set_index(i);
      l->set_checksum(sum);
    }
    auto value = updated.SerializeAsString();
    if (value != item.value()) {
      Txn t;
      *t.add_guards() = item;
      assign(t.add_writes(), item.key(), value);
      catalog.execute(t);
      ++rebalanced;
    }
  }

public:
  Catalog catalog;
  std::atomic<uint64_t> live = 0, damaged = 0, repaired = 0, rebalanced = 0,
                        repair_errors = 0, written = 0, logical = 0;
  Store() {
    for (auto &s : endpoints("DISKS"))
      disks.emplace(s, Disk::NewStub(channel(s)));
    if (!quorum || quorum > copies || copies > disks.size() ||
        disks.size() > 32)
      throw std::runtime_error("invalid placement policy");
    heartbeat();
    monitor = std::jthread([this](std::stop_token stop) {
      while (!stop.stop_requested()) {
        std::this_thread::sleep_for(750ms);
        heartbeat();
      }
    });
    worker = std::jthread([this](std::stop_token stop) {
      std::string after;
      while (!stop.stop_requested()) {
        std::this_thread::sleep_for(750ms);
        try {
          Txn t;
          t.set_read("v/");
          t.set_scan(true);
          t.set_after(after);
          auto batch = catalog.execute(t);
          for (auto &pair : batch.items()) {
            if (stop.stop_requested())
              return;
            after = pair.key();
            try {
              repair(pair);
            } catch (const Error &) {
              ++repair_errors;
            }
          }
          if (batch.items_size() < 32)
            after.clear();
        } catch (const Error &) {
          ++repair_errors;
        }
      }
    });
  }
  ~Store() {
    monitor.request_stop();
    worker.request_stop();
    monitor.join();
    worker.join();
  }
  Manifest write(const Bytes &data, bool coded, std::string type) {
    Manifest m;
    m.set_version(id());
    m.set_size(data.size());
    m.set_checksum(digest(data));
    m.set_etag(m.checksum());
    m.set_type(type);
    m.set_coded(coded);
    m.set_copies(coded ? 6 : copies);
    auto nodes = placement(m);
    auto need = coded ? 6 : quorum;
    if (nodes.size() < need)
      throw Error{503, "InsufficientStorageNodes"};
    Parts parts;
    if (coded)
      parts = encode(data);
    std::vector<std::future<Location>> jobs;
    for (unsigned i = 0; i < nodes.size(); i++) {
      jobs.emplace_back(std::async(std::launch::async, [&, i] {
        auto &b = coded ? parts[i] : data;
        auto sum = coded ? digest(b) : m.checksum();
        Location l;
        if (put(nodes[i], m, i, b, sum)) {
          l.set_node(nodes[i]);
          l.set_index(i);
          l.set_checksum(sum);
          written += b.size();
        }
        return l;
      }));
    }
    for (auto &job : jobs) {
      auto l = job.get();
      if (!l.node().empty())
        *m.add_locations() = l;
    }
    if (static_cast<unsigned>(m.locations_size()) < need)
      throw Error{503, "WriteQuorumUnavailable"};
    logical += data.size();
    return m;
  }
  Bytes read(const Manifest &m,
             std::set<std::pair<std::string, unsigned>> *valid = nullptr) {
    auto good = fetch(m, valid);
    if (good.size() < (m.coded() ? 4u : 1u))
      throw Error{503, "DataUnavailable"};
    auto data =
        m.coded() ? decode(good, m.size()) : std::move(good.begin()->second);
    if (data.size() != m.size() || digest(data) != m.checksum())
      throw Error{503, "CorruptObject"};
    return data;
  }
};
} // namespace titan

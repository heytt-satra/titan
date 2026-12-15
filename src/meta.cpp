#include "db.hpp"
#include <future>
#include <iostream>
#include <random>
#include <thread>
namespace titan {
using Index = uint64_t;
using Clock = std::chrono::steady_clock;
class Consensus final : public Meta::Service {
  DB db;
  std::mutex state, serial;
  std::string me = env("NODE_ID");
  std::map<std::string, std::unique_ptr<Meta::Stub>> peers;
  std::map<std::string, Index> next;
  std::mt19937 rng{std::random_device{}()};
  Clock::time_point deadline;
  std::vector<Entry> log{Entry{}};
  Index term = 0, commit = 0;
  std::string vote;
  bool leader = false;
  std::jthread ticker;
  Index last() const { return log.size() - 1; }
  size_t majority() const { return (peers.size() + 1) / 2 + 1; }
  void reset() {
    deadline = Clock::now() + std::chrono::milliseconds(600 + rng() % 500);
  }
  static std::string key(Index i) { return "entry/" + std::to_string(i); }
  Index number(const std::string &k) {
    auto s = db.get(k);
    return s.empty() ? 0 : std::stoull(s);
  }
  void hard() {
    rocksdb::WriteBatch b;
    b.Put("term", std::to_string(term));
    b.Put("vote", vote);
    db.sync(b);
  }
  void observe(Index t) {
    if (t > term) {
      term = t;
      vote.clear();
      leader = false;
      hard();
      reset();
    }
  }
  void append(rocksdb::WriteBatch &b, const Entry &e) {
    log.push_back(e);
    b.Put(key(last()), e.SerializeAsString());
    b.Put("last", std::to_string(last()));
  }
  void advance(rocksdb::WriteBatch &b, Index end) {
    if (end <= commit)
      return;
    while (commit < end) {
      for (auto &p : log[++commit].writes()) {
        if (p.value().empty())
          b.Delete("kv/" + p.key());
        else
          b.Put("kv/" + p.key(), p.value());
      }
    }
    b.Put("commit", std::to_string(commit));
  }
  Status Inspect(ServerContext *c, const Empty *, Result *r) override {
    if (!allowed(c))
      return denied();
    std::lock_guard lock(state);
    r->set_leader(leader);
    r->set_term(term);
    r->set_committed(commit);
    return Status::OK;
  }
  Status Vote(ServerContext *c, const VoteRequest *q, Answer *a) override {
    if (!allowed(c))
      return denied();
    std::lock_guard lock(state);
    observe(q->term());
    a->set_term(term);
    bool fresh = q->last_term() > log.back().term() ||
                 (q->last_term() == log.back().term() && q->index() >= last());
    if (q->term() == term && fresh &&
        (vote.empty() || vote == q->candidate())) {
      vote = q->candidate();
      hard();
      reset();
      a->set_ok(true);
    }
    return Status::OK;
  }
  Status Append(ServerContext *c, const AppendRequest *q, Answer *a) override {
    if (!allowed(c))
      return denied();
    std::lock_guard lock(state);
    observe(q->term());
    a->set_term(term);
    if (q->term() != term)
      return Status::OK;
    leader = false;
    reset();
    if (q->prev() > last() || log[q->prev()].term() != q->prev_term()) {
      a->set_next(std::min(last() + 1, q->prev()));
      return Status::OK;
    }
    rocksdb::WriteBatch b;
    Index i = q->prev();
    for (auto &e : q->entries()) {
      ++i;
      if (i <= last() && log[i].term() != e.term()) {
        if (i <= commit)
          throw std::logic_error("committed prefix conflict");
        while (last() >= i) {
          b.Delete(key(last()));
          log.pop_back();
        }
      }
      if (i > last())
        append(b, e);
    }
    // A follower may still have an unrelated tail beyond this batch.
    advance(b, std::min(i, q->commit()));
    if (b.Count())
      db.sync(b);
    a->set_next(i + 1);
    a->set_ok(true);
    return Status::OK;
  }
  // Only serial is held across outbound RPCs. Followers can vote and append
  // concurrently.
  void campaign() {
    VoteRequest q;
    {
      std::lock_guard lock(state);
      if (leader || Clock::now() < deadline)
        return;
      ++term;
      vote = me;
      hard();
      reset();
      q.set_term(term);
      q.set_candidate(me);
      q.set_index(last());
      q.set_last_term(log.back().term());
    }
    std::vector<std::future<Answer>> jobs;
    for (auto &[name, peer] : peers)
      jobs.emplace_back(std::async(std::launch::async, [p = peer.get(), &q] {
        ClientContext ctx;
        prepare(ctx, 180);
        Answer a;
        p->Vote(&ctx, q, &a);
        return a;
      }));
    size_t votes = 1;
    for (auto &f : jobs) {
      auto a = f.get();
      std::lock_guard lock(state);
      observe(a.term());
      votes += a.ok();
    }
    std::lock_guard lock(state);
    if (term != q.term() || votes < majority() || vote != me)
      return;
    leader = true;
    for (auto &[name, _] : peers)
      next[name] = last() + 1;
    // A current-term entry fences uncommitted history before serving any
    // clients.
    Entry barrier;
    barrier.set_term(term);
    rocksdb::WriteBatch b;
    append(b, barrier);
    db.sync(b);
    std::cerr << "leader " << me << " term " << term << std::endl;
  }
  bool round() {
    Index epoch, target;
    std::vector<std::future<std::pair<std::string, Answer>>> jobs;
    {
      std::lock_guard lock(state);
      if (!leader)
        return false;
      epoch = term;
      target = last();
      for (auto &[name, peer] : peers) {
        AppendRequest q;
        q.set_term(term);
        q.set_commit(commit);
        auto first = next.at(name);
        q.set_prev(first - 1);
        q.set_prev_term(log[first - 1].term());
        for (auto i = first; i <= target && i < first + 64; i++)
          *q.add_entries() = log[i];
        jobs.push_back(std::async(
            std::launch::async, [n = name, p = peer.get(), req = std::move(q)] {
              ClientContext ctx;
              prepare(ctx, 180);
              Answer a;
              if (!p->Append(&ctx, req, &a).ok())
                a.Clear();
              return std::make_pair(n, a);
            }));
      }
    }
    size_t votes = 1;
    for (auto &f : jobs) {
      auto [name, a] = f.get();
      std::lock_guard lock(state);
      observe(a.term());
      if (term != epoch || !leader || a.term() != term)
        continue;
      next[name] = std::clamp<Index>(a.next(), 1, target + 1);
      if (a.ok() && a.next() == target + 1)
        ++votes;
    }
    std::lock_guard lock(state);
    if (!leader || term != epoch || votes < majority() ||
        log[target].term() != term)
      return false;
    if (commit < target) {
      rocksdb::WriteBatch b;
      advance(b, target);
      db.sync(b);
    }
    return true;
  }
  Status Execute(ServerContext *c, const Txn *q, Result *out) override {
    if (!allowed(c))
      return denied();
    const Status retry{StatusCode::UNAVAILABLE, "leader quorum unavailable"};
    std::lock_guard one(serial);
    if (c->IsCancelled())
      return retry;
    // Reads and guarded updates need a fresh quorum. Plain writes can fence in
    // their own round.
    bool fence = q->writes().empty() || !q->guards().empty();
    if (fence && !round())
      return retry;
    {
      std::lock_guard lock(state);
      if (!leader)
        return retry;
      for (auto &g : q->guards())
        if (db.get("kv/" + g.key()) != g.value())
          return {StatusCode::ABORTED, "precondition"};
      if (q->writes().empty()) {
        if (q->scan()) {
          auto it = db.iterator();
          std::string prefix = "kv/" + q->read();
          for (it->Seek(q->after().empty() ? prefix : "kv/" + q->after());
               it->Valid() && out->items_size() < 32; it->Next()) {
            auto k = it->key().ToString();
            if (!k.starts_with(prefix))
              break;
            if (k.substr(3) == q->after())
              continue;
            auto *p = out->add_items();
            p->set_key(k.substr(3));
            p->set_value(it->value().ToString());
          }
          if (!it->status().ok())
            throw std::runtime_error("scan");
        } else {
          auto v = db.get("kv/" + q->read());
          if (!v.empty()) {
            auto *p = out->add_items();
            p->set_key(q->read());
            p->set_value(v);
          }
        }
        return Status::OK;
      }
      Entry e;
      e.set_term(term);
      *e.mutable_writes() = q->writes();
      rocksdb::WriteBatch batch;
      append(batch, e);
      db.sync(batch);
    }
    return round() ? Status::OK
                   : Status{StatusCode::UNKNOWN, "commit outcome unknown"};
  }

public:
  Consensus() {
    auto members = endpoints("META");
    for (auto &s : members)
      if (s != me)
        peers.emplace(s, Meta::NewStub(channel(s)));
    if (peers.size() + 1 != members.size() || members.size() % 2 == 0)
      throw std::runtime_error("odd META including NODE_ID required");
    term = number("term");
    commit = number("commit");
    vote = db.get("vote");
    auto end = number("last");
    if (commit > end)
      throw std::runtime_error("invalid commit index");
    for (Index i = 1; i <= end; i++) {
      Entry e;
      if (!e.ParseFromString(db.get(key(i))) || !e.term())
        throw std::runtime_error("invalid log");
      log.push_back(e);
    }
    reset();
    ticker = std::jthread([this](std::stop_token token) {
      while (!token.stop_requested()) {
        {
          std::lock_guard one(serial);
          campaign();
          round();
        }
        std::this_thread::sleep_for(85ms);
      }
    });
  }
};
} // namespace titan
int main() {
  titan::secret();
  titan::Consensus s;
  titan::serve(s);
}

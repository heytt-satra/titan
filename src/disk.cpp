#include "db.hpp"
namespace titan {
class Storage final : public Disk::Service {
  DB db;
  Status Ping(ServerContext *c, const Empty *, Empty *) override {
    return allowed(c) ? Status::OK : denied();
  }
  Status Store(ServerContext *c, const Blob *b, Empty *) override {
    if (!allowed(c))
      return denied();
    if (b->key().empty() || b->checksum() != digest(b->data()))
      return {StatusCode::DATA_LOSS, "checksum"};
    rocksdb::WriteBatch batch;
    batch.Put(b->key(), b->SerializeAsString());
    db.sync(batch);
    return Status::OK;
  }
  Status Fetch(ServerContext *c, const Blob *req, Blob *out) override {
    if (!allowed(c))
      return denied();
    auto v = db.get(req->key());
    if (v.empty())
      return {StatusCode::NOT_FOUND, "missing"};
    if (!out->ParseFromString(v) || out->key() != req->key() ||
        digest(out->data()) != out->checksum())
      return {StatusCode::DATA_LOSS, "damaged"};
    return Status::OK;
  }
};
} // namespace titan
int main() {
  titan::Storage s;
  titan::serve(s);
}

#pragma once
#include "rpc.hpp"
#include <rocksdb/db.h>
namespace titan {
class DB {
  std::unique_ptr<rocksdb::DB> db;

public:
  DB() {
    rocksdb::Options o;
    o.create_if_missing = true;
    o.paranoid_checks = true;
    o.compression = rocksdb::kNoCompression;
    rocksdb::DB *raw = nullptr;
    auto s = rocksdb::DB::Open(o, env("DATA_DIR", "data"), &raw);
    if (!s.ok())
      throw std::runtime_error(s.ToString());
    db.reset(raw);
  }
  std::string get(const std::string &k) const {
    std::string v;
    auto s = db->Get({}, k, &v);
    if (!s.ok() && !s.IsNotFound())
      throw std::runtime_error(s.ToString());
    return v;
  }
  void sync(rocksdb::WriteBatch &batch) {
    rocksdb::WriteOptions opts;
    opts.sync = true;
    auto s = db->Write(opts, &batch);
    if (!s.ok())
      throw std::runtime_error(s.ToString());
  }
  auto iterator() {
    return std::unique_ptr<rocksdb::Iterator>(db->NewIterator({}));
  }
};
} // namespace titan

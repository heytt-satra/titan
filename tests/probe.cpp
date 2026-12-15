#include "rpc.hpp"
#include <iostream>
using namespace titan;
int main(int argc, char **argv) {
  if (argc < 3)
    return 2;
  ClientContext ctx;
  prepare(ctx, 1000);
  auto ch = channel(argv[2]);
  auto m = Meta::NewStub(ch);
  std::string op = argv[1];
  Result r;
  Status status;
  if (op == "status") {
    status = m->Inspect(&ctx, Empty{}, &r);
    if (status.ok())
      std::cout << r.leader() << " " << r.term() << " " << r.committed();
  } else if (op == "corrupt" && argc == 4) {
    Blob b;
    b.set_key(argv[3]);
    b.set_data("wrong payload");
    b.set_checksum(digest(b.data()));
    Empty e;
    status = Disk::NewStub(ch)->Store(&ctx, b, &e);
  } else if (op == "fetch" && argc == 4) {
    Blob b, out;
    b.set_key(argv[3]);
    status = Disk::NewStub(ch)->Fetch(&ctx, b, &out);
    if (status.ok())
      std::cout << out.checksum();
  } else if (argc >= 4) {
    Txn t;
    t.set_read(argv[3]);
    if (op == "put" && argc == 5) {
      auto p = t.add_writes();
      p->set_key(argv[3]);
      p->set_value(argv[4]);
    }
    status = m->Execute(&ctx, t, &r);
    if (status.ok() && r.items_size()) {
      auto v = r.items(0).value();
      if (op == "locations") {
        Manifest a;
        if (!a.ParseFromString(v))
          return 3;
        for (auto &l : a.locations())
          std::cout << l.node() << " " << l.index() << " " << l.checksum()
                    << "\n";
      } else
        std::cout << v;
    }
  } else
    return 2;
  if (!status.ok()) {
    std::cerr << status.error_message() << "\n";
    return 1;
  }
  return 0;
}

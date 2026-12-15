#include "auth.hpp"
#include "store.hpp"
#include <charconv>
#include <tinyxml2.h>
namespace titan {
using Req = httplib::Request;
using Res = httplib::Response;
constexpr size_t limit = 32 * 1024 * 1024;
static std::string xml(std::string_view s) {
  std::string out;
  for (char c : s)
    switch (c) {
    case '&':
      out += "&amp;";
      break;
    case '<':
      out += "&lt;";
      break;
    case '>':
      out += "&gt;";
      break;
    default:
      out += c;
    }
  return out;
}
static std::string tag(const Manifest &m) { return "\"" + m.etag() + "\""; }
static int number(std::string_view s) {
  int i = 0;
  auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), i);
  if (ec != std::errc{} || end != s.data() + s.size() || i < 1 || i > 10000)
    throw Error{400, "InvalidPart"};
  return i;
}
class Gateway {
  Store store;
  Catalog &meta = store.catalog;
  const std::string access = env("ACCESS_KEY"), key = env("SECRET_KEY");
  std::atomic<uint64_t> requests = 0, errors = 0;
  static std::string version(const std::string &k, const std::string &v) {
    return "v/" + k + "/" + v;
  }
  Manifest lookup(const std::string &k, const std::string &v) {
    if (v.size() != 32)
      throw Error{404, "NoSuchKey"};
    return parse(meta.get(version(k, v)));
  }
  void publish(const Req &r, Res &res, const std::string &k, const Manifest &m,
               Txn &t) {
    auto match = r.get_header_value("If-Match"),
         none = r.get_header_value("If-None-Match");
    if (!match.empty() || !none.empty()) {
      auto old = meta.get("h/" + k);
      auto prev = old.empty() ? Manifest{} : lookup(k, old);
      bool exists = !old.empty() && !prev.deleted();
      if ((!none.empty() && (none != "*" || exists)) ||
          (!match.empty() && (!exists || (match != "*" && match != tag(prev)))))
        throw Error{412, "PreconditionFailed"};
      assign(t.add_guards(), "h/" + k, old);
    }
    assign(t.add_writes(), version(k, m.version()), m.SerializeAsString());
    assign(t.add_writes(), "h/" + k, m.version());
    meta.execute(t);
    res.set_header("x-amz-version-id", m.version());
    if (!m.deleted())
      res.set_header("ETag", tag(m));
  }
  void handle(const Req &r, Res &res) {
    if (!verify(r, access, key))
      throw Error{403, "SignatureDoesNotMatch"};
    auto sep = r.path.find('/', 1);
    if (sep == std::string::npos || sep == 1 || sep + 1 >= r.path.size() ||
        r.path.size() > 1100)
      throw Error{400, "InvalidURI"};
    auto bucket = r.path.substr(1, sep - 1), object = r.path.substr(sep + 1);
    auto k = digest(r.path);
    auto v = r.get_param_value("versionId");
    auto upload = r.get_param_value("uploadId");
    auto type = r.get_header_value("Content-Type");
    if (type.empty())
      type = "application/octet-stream";
    auto mode = r.get_header_value("x-amz-meta-titan-codec");
    if (!mode.empty() && mode != "rs42" && mode != "replica")
      throw Error{400, "InvalidArgument"};
    bool coded = mode == "rs42";
    if (r.method == "GET" || r.method == "HEAD") {
      if (!upload.empty())
        throw Error{501, "NotImplemented"};
      if (v.empty())
        v = meta.get("h/" + k);
      auto m = lookup(k, v);
      res.set_header("x-amz-version-id", v);
      if (m.deleted()) {
        res.set_header("x-amz-delete-marker", "true");
        throw Error{404, "NoSuchKey"};
      }
      res.set_header("ETag", tag(m));
      res.set_header("Accept-Ranges", "bytes");
      res.set_header("x-amz-meta-titan-codec", m.coded() ? "rs42" : "replica");
      res.set_header("x-amz-meta-sha256", m.checksum());
      if (r.get_header_value("If-None-Match") == tag(m)) {
        res.status = 304;
        return;
      }
      if (r.has_header("If-Match") &&
          r.get_header_value("If-Match") != tag(m) &&
          r.get_header_value("If-Match") != "*")
        throw Error{412, "PreconditionFailed"};
      if (r.ranges.size() > 1)
        throw Error{416, "InvalidRange"};
      if (r.method == "HEAD") {
        res.set_content_provider(
            m.size(), m.type(),
            [](size_t, size_t, httplib::DataSink &) { return false; });
      } else
        res.set_content(store.read(m), m.type());
      return;
    }
    if (!v.empty())
      throw Error{501, "NotImplemented"};
    Txn t;
    if (r.method == "POST" && r.has_param("uploads")) {
      auto u = id();
      assign(t.add_writes(), "u/" + k + "/" + u, (coded ? "1" : "0") + type);
      meta.execute(t);
      res.set_content("<InitiateMultipartUploadResult><Bucket>" + xml(bucket) +
                          "</Bucket><Key>" + xml(object) + "</Key><UploadId>" +
                          u + "</UploadId></InitiateMultipartUploadResult>",
                      "application/xml");
      return;
    }
    if (!upload.empty()) {
      if (upload.size() != 32)
        throw Error{404, "NoSuchUpload"};
      auto root = "u/" + k + "/" + upload;
      auto state = meta.get(root);
      if (state.empty())
        throw Error{404, "NoSuchUpload"};
      assign(t.add_guards(), root, state);
      auto part = [&](int i) { return root + "/" + std::to_string(i); };
      if (r.method == "PUT") {
        auto i = number(r.get_param_value("partNumber"));
        auto m = store.write(r.body, false, type);
        assign(t.add_writes(), part(i), m.SerializeAsString());
        meta.execute(t);
        res.set_header("ETag", tag(m));
        return;
      }
      assign(t.add_writes(), root, "");
      if (r.method == "DELETE") {
        meta.execute(t);
        res.status = 204;
        return;
      }
      tinyxml2::XMLDocument doc;
      if (doc.Parse(r.body.data(), r.body.size()) != tinyxml2::XML_SUCCESS ||
          !doc.FirstChildElement("CompleteMultipartUpload"))
        throw Error{400, "MalformedXML"};
      Bytes body;
      int last = 0, count = 0;
      for (auto p = doc.RootElement()->FirstChildElement("Part"); p;
           p = p->NextSiblingElement("Part")) {
        auto n = p->FirstChildElement("PartNumber"),
             e = p->FirstChildElement("ETag");
        if (!n || !e || !n->GetText() || !e->GetText() || ++count > 128)
          throw Error{400, "InvalidPart"};
        int i = number(n->GetText());
        if (i <= last)
          throw Error{400, "InvalidPartOrder"};
        last = i;
        auto raw = meta.get(part(i));
        if (raw.empty())
          throw Error{400, "InvalidPart"};
        auto m = parse(raw);
        if (tag(m) != e->GetText())
          throw Error{400, "InvalidPart"};
        if (m.size() > limit - body.size())
          throw Error{413, "EntityTooLarge"};
        body += store.read(m);
        assign(t.add_guards(), part(i), raw);
        assign(t.add_writes(), part(i), "");
      }
      if (!last)
        throw Error{400, "InvalidPart"};
      auto m = store.write(body, state[0] == '1', state.substr(1));
      m.set_etag(m.checksum() + "-" + std::to_string(count));
      publish(r, res, k, m, t);
      res.set_content("<CompleteMultipartUploadResult><Bucket>" + xml(bucket) +
                          "</Bucket><Key>" + xml(object) + "</Key><ETag>" +
                          tag(m) + "</ETag></CompleteMultipartUploadResult>",
                      "application/xml");
      return;
    }
    if (r.method == "DELETE") {
      Manifest m;
      m.set_version(id());
      m.set_deleted(true);
      publish(r, res, k, m, t);
      res.status = 204;
      res.set_header("x-amz-delete-marker", "true");
      return;
    }
    if (r.method != "PUT")
      throw Error{400, "InvalidRequest"};
    auto m = store.write(r.body, coded, type);
    publish(r, res, k, m, t);
    res.status = 200;
  }

public:
  void run() {
    if (access.empty() || key.size() < 16)
      throw std::runtime_error("set ACCESS_KEY and SECRET_KEY (16+ bytes)");
    httplib::Server http;
    http.new_task_queue = []() { return new httplib::ThreadPool(8); };
    http.set_payload_max_length(limit);
    http.set_read_timeout(15, 0);
    http.set_write_timeout(15, 0);
    http.Get("/healthz", [](const Req &, Res &res) {
      res.set_content("ok\n", "text/plain");
    });
    http.Get("/readyz", [&](const Req &, Res &res) {
      try {
        meta.get("ready");
        res.status =
            store.live >= std::stoul(env("WRITE_QUORUM", "2")) ? 200 : 503;
      } catch (...) {
        res.status = 503;
      }
    });
    http.Get("/metrics", [&](const Req &, Res &res) {
      std::ostringstream o;
      o << "titan_requests_total " << requests << "\ntitan_errors_total "
        << errors << "\ntitan_live_disks " << store.live
        << "\ntitan_checksum_failures_total " << store.damaged
        << "\ntitan_repaired_shards_total " << store.repaired
        << "\ntitan_rebalanced_versions_total " << store.rebalanced
        << "\ntitan_repair_errors_total " << store.repair_errors
        << "\ntitan_shard_bytes_written_total " << store.written
        << "\ntitan_logical_bytes_written_total " << store.logical << "\n";
      res.set_content(o.str(), "text/plain; version=0.0.4");
    });
    auto route = [&](const Req &r, Res &res) {
      ++requests;
      auto request = id();
      res.set_header("x-amz-request-id", request);
      try {
        handle(r, res);
      } catch (const Error &e) {
        ++errors;
        res.status = e.code;
        res.set_content("<Error><Code>" + e.reason + "</Code><RequestId>" +
                            request + "</RequestId></Error>",
                        "application/xml");
      } catch (const std::exception &e) {
        ++errors;
        std::cerr << request << " " << e.what() << "\n";
        res.status = 500;
      }
    };
    for (auto path : {"/[^/]+/.+"}) {
      http.Put(path, route);
      http.Get(path, route);
      http.Delete(path, route);
      http.Post(path, route);
    }
    if (!http.listen("0.0.0.0", std::stoi(env("HTTP_PORT", "9000"))))
      throw std::runtime_error("HTTP bind failed");
  }
};
} // namespace titan
int main() {
  titan::Gateway app;
  app.run();
}

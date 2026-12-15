#pragma once
#include "core.hpp"
#include <algorithm>
#include <ctime>
#include <httplib.h>
#include <openssl/crypto.h>
#include <openssl/hmac.h>
#include <sstream>
namespace titan {
inline Bytes mac(const Bytes &key, const std::string &s) {
  unsigned char buf[32];
  if (!HMAC(EVP_sha256(), key.data(), key.size(),
            reinterpret_cast<const unsigned char *>(s.data()), s.size(), buf,
            nullptr))
    throw std::runtime_error("HMAC");
  return {reinterpret_cast<char *>(buf), 32};
}
inline std::vector<std::string> split(const std::string &s, char sep) {
  std::istringstream stream(s);
  std::string field;
  std::vector<std::string> parts;
  while (std::getline(stream, field, sep))
    parts.push_back(field);
  return parts;
}
inline std::string normalize(const std::string &s) {
  std::istringstream in(s);
  std::string word, result;
  while (in >> word) {
    if (!result.empty())
      result += ' ';
    result += word;
  }
  return result;
}
inline bool verify(const httplib::Request &r, const std::string &access,
                   const std::string &secret_key) {
  auto auth = r.get_header_value("Authorization");
  const std::string prefix = "AWS4-HMAC-SHA256 Credential=" + access + "/";
  if (!auth.starts_with(prefix))
    return false;
  auto fields = split(auth.substr(prefix.size()), ',');
  if (fields.size() != 3)
    return false;
  auto scope = split(fields[0], '/');
  auto names = normalize(fields[1]);
  auto sig = normalize(fields[2]);
  if (scope.size() != 4 || scope[2] != "s3" || scope[3] != "aws4_request" ||
      !names.starts_with("SignedHeaders=") || !sig.starts_with("Signature="))
    return false;
  names.erase(0, 14);
  sig.erase(0, 10);
  auto date = r.get_header_value("x-amz-date");
  auto hash = r.get_header_value("x-amz-content-sha256");
  std::tm tm{};
  if (date.size() != 16 || date.substr(0, 8) != scope[0] ||
      !strptime(date.c_str(), "%Y%m%dT%H%M%SZ", &tm) ||
      std::abs(std::difftime(std::time(nullptr), timegm(&tm))) > 900)
    return false;
  if (hash != digest(r.body))
    return false;
  auto signed_names = split(names, ';');
  std::string headers;
  for (auto key : {"host", "x-amz-date", "x-amz-content-sha256"})
    if (std::find(signed_names.begin(), signed_names.end(), key) ==
        signed_names.end())
      return false;
  for (auto &[k, v] : r.headers) {
    auto key = k;
    std::transform(key.begin(), key.end(), key.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    if ((key.starts_with("x-amz-") || key == "if-match" ||
         key == "if-none-match") &&
        std::find(signed_names.begin(), signed_names.end(), key) ==
            signed_names.end())
      return false;
  }
  for (auto &k : signed_names) {
    if (r.get_header_value_count(k) != 1)
      return false;
    headers += k + ":" + normalize(r.get_header_value(k)) + "\n";
  }
  auto pos = r.target.find('?');
  std::string query;
  if (pos != std::string::npos) {
    auto parts = split(r.target.substr(pos + 1), '&');
    for (auto &p : parts)
      if (p.find('=') == std::string::npos)
        p += '=';
    std::sort(parts.begin(), parts.end());
    for (auto &p : parts) {
      if (!query.empty())
        query += '&';
      query += p;
    }
  }
  auto canonical = r.method + "\n" + r.target.substr(0, pos) + "\n" + query +
                   "\n" + headers + "\n" + names + "\n" + hash;
  Bytes key = "AWS4" + secret_key;
  for (auto &s : scope)
    key = mac(key, s);
  auto expected = hex(mac(key, "AWS4-HMAC-SHA256\n" + date + "\n" + fields[0] +
                                   "\n" + digest(canonical)));
  return sig.size() == expected.size() &&
         CRYPTO_memcmp(sig.data(), expected.data(), sig.size()) == 0;
}
} // namespace titan

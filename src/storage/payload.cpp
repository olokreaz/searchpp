#include "semgraph/payload.hpp"
#include <llvm/Support/JSON.h>
#include <llvm/Support/LEB128.h>
#include <stdexcept>

namespace semgraph::payload {
namespace {
constexpr char Call = 1, Flow = 2;
void put(std::string &out, std::string_view field) {
  uint8_t bytes[10];
  auto size = llvm::encodeULEB128(field.size(), bytes);
  out.append(reinterpret_cast<const char *>(bytes), size);
  out.append(field);
}
std::string take(std::string_view &input) {
  const auto *p = reinterpret_cast<const uint8_t *>(input.data());
  const char *error = nullptr;
  unsigned n = 0;
  auto len = llvm::decodeULEB128(p, &n, p + input.size(), &error);
  if (error || n > input.size() || len > input.size() - n)
    throw std::runtime_error("Invalid metadata length");
  input.remove_prefix(n);
  auto field = input.substr(0, len);
  input.remove_prefix(len);
  if (!llvm::json::isUTF8(llvm::StringRef(field)))
    throw std::runtime_error("Invalid UTF-8 in metadata");
  return std::string(field);
}
} // namespace
bool packed(std::string_view s) {
  return !s.empty() && (s.front() == Call || s.front() == Flow);
}
std::string calls() {
  return std::string(1, Call);
}
void append(std::string &out, std::string_view text, std::string_view type,
            std::optional<std::string_view> value) {
  put(out, text);
  put(out, type);
  out.push_back(value.has_value());
  if (value)
    put(out, *value);
}
std::string flow(std::string_view op, std::string_view expr, std::string_view detail,
                 std::string_view site, std::string_view context) {
  std::string out(1, Flow);
  for (auto s : {op, expr, detail, site, context})
    put(out, s);
  return out;
}
std::string json(std::string_view bytes) {
  if (!packed(bytes))
    return std::string(bytes);
  auto tag = bytes.front();
  bytes.remove_prefix(1);
  if (tag == Flow) {
    llvm::json::Object obj;
    obj["operation"] = take(bytes);
    obj["expression"] = take(bytes);
    auto detail = take(bytes), site = take(bytes), context = take(bytes);
    if (!detail.empty())
      obj["detail"] = std::move(detail);
    if (!site.empty()) {
      obj["callsite"] = std::move(site);
      obj["call_context"] = std::move(context);
    }
    if (!bytes.empty())
      throw std::runtime_error("Invalid flow metadata");
    return llvm::formatv("{0}", llvm::json::Value(std::move(obj))).str();
  }
  llvm::json::Array list;
  while (!bytes.empty()) {
    llvm::json::Object arg;
    arg["text"] = take(bytes);
    arg["type"] = take(bytes);
    if (bytes.empty() || (bytes.front() != 0 && bytes.front() != 1))
      throw std::runtime_error("Invalid argument flags");
    bool value = bytes.front();
    bytes.remove_prefix(1);
    if (value)
      arg["value"] = take(bytes);
    list.push_back(std::move(arg));
  }
  return llvm::formatv("{0}", llvm::json::Value(std::move(list))).str();
}
std::string pack(std::string_view legacy) {
  if (legacy.empty() || (legacy.front() != '[' && legacy.front() != '{'))
    return std::string(legacy);
  auto parsed = llvm::json::parse(llvm::StringRef(legacy));
  if (!parsed) {
    llvm::consumeError(parsed.takeError());
    return std::string(legacy);
  }
  std::string out;
  if (auto *list = parsed->getAsArray()) {
    out = calls();
    for (auto &item : *list) {
      auto *arg = item.getAsObject();
      if (!arg)
        return std::string(legacy);
      append(out, arg->getString("text").value_or(""), arg->getString("type").value_or(""),
             arg->getString("value"));
    }
  } else if (auto *obj = parsed->getAsObject()) {
    auto field = [&](auto key) { return obj->getString(key).value_or(""); };
    out = flow(field("operation"), field("expression"), field("detail"), field("callsite"),
               field("call_context"));
  }
  // Unknown extensions or formatting must survive an upgrade byte for byte.
  return json(out) == legacy ? out : std::string(legacy);
}
} // namespace semgraph::payload

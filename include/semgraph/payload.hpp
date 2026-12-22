#pragma once
#include <optional>
#include <string>
#include <string_view>

namespace semgraph::payload {
// Private storage encoding. The public query result still exposes JSON.
std::string calls();
void append(std::string &out, std::string_view text, std::string_view type,
            std::optional<std::string_view> value);
std::string flow(std::string_view operation, std::string_view expression, std::string_view detail,
                 std::string_view site, std::string_view context);
std::string pack(std::string_view legacy);
std::string json(std::string_view bytes);
bool packed(std::string_view bytes);
} // namespace semgraph::payload

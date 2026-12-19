#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace kestrel::detail {

struct JsonValue;
using JsonArray = std::vector<JsonValue>;
using JsonObject = std::map<std::string, JsonValue, std::less<>>;

struct JsonValue final {
    using Storage = std::variant<
        std::nullptr_t,
        bool,
        std::int64_t,
        double,
        std::string,
        JsonArray,
        JsonObject>;

    Storage data{nullptr};

    [[nodiscard]] bool is_null() const noexcept { return std::holds_alternative<std::nullptr_t>(data); }
    [[nodiscard]] bool is_bool() const noexcept { return std::holds_alternative<bool>(data); }
    [[nodiscard]] bool is_int() const noexcept { return std::holds_alternative<std::int64_t>(data); }
    [[nodiscard]] bool is_number() const noexcept {
        return std::holds_alternative<std::int64_t>(data) || std::holds_alternative<double>(data);
    }
    [[nodiscard]] bool is_string() const noexcept { return std::holds_alternative<std::string>(data); }
    [[nodiscard]] bool is_array() const noexcept { return std::holds_alternative<JsonArray>(data); }
    [[nodiscard]] bool is_object() const noexcept { return std::holds_alternative<JsonObject>(data); }

    [[nodiscard]] std::optional<double> as_double() const noexcept {
        if (const auto* i = std::get_if<std::int64_t>(&data)) {
            return static_cast<double>(*i);
        }
        if (const auto* d = std::get_if<double>(&data)) {
            return *d;
        }
        return std::nullopt;
    }

    [[nodiscard]] const JsonValue* find(std::string_view key) const noexcept {
        const auto* obj = std::get_if<JsonObject>(&data);
        if (obj == nullptr) {
            return nullptr;
        }
        const auto it = obj->find(key);
        return it == obj->end() ? nullptr : &it->second;
    }
};

struct JsonParseResult final {
    std::optional<JsonValue> value;
    std::string error;

    [[nodiscard]] bool ok() const noexcept { return value.has_value(); }
};

[[nodiscard]] JsonParseResult parse_json(
    std::string_view input,
    std::size_t max_depth = 64U);

} // namespace kestrel::detail

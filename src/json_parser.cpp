#include "json_parser.hpp"

#include <charconv>
#include <cctype>
#include <cmath>
#include <cstdlib>

namespace kestrel::detail {
namespace {

constexpr std::size_t kMaxJsonBytes = 16ULL * 1024ULL * 1024ULL;

class Parser final {
public:
    Parser(const std::string_view input, const std::size_t max_depth) noexcept
        : input_(input), max_depth_(max_depth) {}

    [[nodiscard]] JsonParseResult parse() {
        if (input_.size() > kMaxJsonBytes) {
            return fail("JSON input exceeds maximum size");
        }
        skip_ws();
        JsonValue root;
        if (!parse_value(root, 0U)) {
            return JsonParseResult{std::nullopt, error_};
        }
        skip_ws();
        if (pos_ != input_.size()) {
            return fail("unexpected trailing characters after JSON root");
        }
        return JsonParseResult{std::move(root), ""};
    }

private:
    std::string_view input_;
    std::size_t pos_{0U};
    std::size_t max_depth_{64U};
    std::string error_;

    [[nodiscard]] JsonParseResult fail(const std::string& msg) const {
        return JsonParseResult{std::nullopt, msg};
    }

    bool set_error(const std::string& msg) {
        if (error_.empty()) {
            error_ = msg + " at offset " + std::to_string(pos_);
        }
        return false;
    }

    void skip_ws() noexcept {
        while (pos_ < input_.size()) {
            const char c = input_[pos_];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    bool parse_value(JsonValue& out, const std::size_t depth) {
        if (depth > max_depth_) {
            return set_error("JSON nesting depth exceeded");
        }
        skip_ws();
        if (pos_ >= input_.size()) {
            return set_error("unexpected end of JSON input");
        }

        const char c = input_[pos_];
        if (c == '{') {
            return parse_object(out, depth);
        }
        if (c == '[') {
            return parse_array(out, depth);
        }
        if (c == '"') {
            std::string str;
            if (!parse_string(str)) {
                return false;
            }
            out.data = std::move(str);
            return true;
        }
        if (c == 't') {
            if (input_.substr(pos_, 4U) == "true") {
                pos_ += 4U;
                out.data = true;
                return true;
            }
            return set_error("invalid literal");
        }
        if (c == 'f') {
            if (input_.substr(pos_, 5U) == "false") {
                pos_ += 5U;
                out.data = false;
                return true;
            }
            return set_error("invalid literal");
        }
        if (c == 'n') {
            if (input_.substr(pos_, 4U) == "null") {
                pos_ += 4U;
                out.data = nullptr;
                return true;
            }
            return set_error("invalid literal");
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            return parse_number(out);
        }
        return set_error("unexpected token");
    }

    bool parse_object(JsonValue& out, const std::size_t depth) {
        ++pos_; // '{'
        skip_ws();
        JsonObject obj;
        if (pos_ < input_.size() && input_[pos_] == '}') {
            ++pos_;
            out.data = std::move(obj);
            return true;
        }

        while (true) {
            skip_ws();
            if (pos_ >= input_.size() || input_[pos_] != '"') {
                return set_error("expected object key string");
            }
            std::string key;
            if (!parse_string(key)) {
                return false;
            }
            skip_ws();
            if (pos_ >= input_.size() || input_[pos_] != ':') {
                return set_error("expected ':' after object key");
            }
            ++pos_;
            JsonValue val;
            if (!parse_value(val, depth + 1U)) {
                return false;
            }
            if (!obj.emplace(std::move(key), std::move(val)).second) {
                return set_error("duplicate object key");
            }
            skip_ws();
            if (pos_ >= input_.size()) {
                return set_error("unterminated object");
            }
            if (input_[pos_] == '}') {
                ++pos_;
                out.data = std::move(obj);
                return true;
            }
            if (input_[pos_] != ',') {
                return set_error("expected ',' or '}' in object");
            }
            ++pos_;
        }
    }

    bool parse_array(JsonValue& out, const std::size_t depth) {
        ++pos_; // '['
        skip_ws();
        JsonArray arr;
        if (pos_ < input_.size() && input_[pos_] == ']') {
            ++pos_;
            out.data = std::move(arr);
            return true;
        }

        while (true) {
            JsonValue elem;
            if (!parse_value(elem, depth + 1U)) {
                return false;
            }
            arr.push_back(std::move(elem));
            skip_ws();
            if (pos_ >= input_.size()) {
                return set_error("unterminated array");
            }
            if (input_[pos_] == ']') {
                ++pos_;
                out.data = std::move(arr);
                return true;
            }
            if (input_[pos_] != ',') {
                return set_error("expected ',' or ']' in array");
            }
            ++pos_;
        }
    }

    bool parse_string(std::string& out) {
        ++pos_; // '"'
        out.clear();
        while (pos_ < input_.size()) {
            const unsigned char uc = static_cast<unsigned char>(input_[pos_]);
            if (uc < 0x20U) {
                return set_error("unescaped control character in string");
            }
            if (uc == '"') {
                ++pos_;
                return true;
            }
            if (uc == '\\') {
                ++pos_;
                if (pos_ >= input_.size()) {
                    return set_error("unterminated escape sequence");
                }
                const char esc = input_[pos_++];
                switch (esc) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        auto parse_hex4 = [this](std::uint32_t& out_code) -> bool {
                            if (pos_ + 4U > input_.size()) {
                                return set_error("truncated unicode escape");
                            }
                            std::uint32_t code = 0U;
                            for (std::size_t i = 0U; i < 4U; ++i) {
                                const char h = input_[pos_++];
                                code <<= 4U;
                                if (h >= '0' && h <= '9') {
                                    code |= static_cast<std::uint32_t>(h - '0');
                                } else if (h >= 'a' && h <= 'f') {
                                    code |= static_cast<std::uint32_t>(10 + (h - 'a'));
                                } else if (h >= 'A' && h <= 'F') {
                                    code |= static_cast<std::uint32_t>(10 + (h - 'A'));
                                } else {
                                    return set_error("invalid hex digit in unicode escape");
                                }
                            }
                            out_code = code;
                            return true;
                        };

                        std::uint32_t code = 0U;
                        if (!parse_hex4(code)) {
                            return false;
                        }
                        if (code >= 0xD800U && code <= 0xDBFFU) {
                            if (pos_ + 2U > input_.size() || input_[pos_] != '\\' || input_[pos_ + 1U] != 'u') {
                                return set_error("unpaired high surrogate in unicode escape");
                            }
                            pos_ += 2U;
                            std::uint32_t low = 0U;
                            if (!parse_hex4(low)) {
                                return false;
                            }
                            if (low < 0xDC00U || low > 0xDFFFU) {
                                return set_error("invalid low surrogate in unicode escape");
                            }
                            code = 0x10000U + (((code - 0xD800U) << 10U) | (low - 0xDC00U));
                        } else if (code >= 0xDC00U && code <= 0xDFFFU) {
                            return set_error("unexpected low surrogate in unicode escape");
                        }

                        if (code <= 0x7FU) {
                            out.push_back(static_cast<char>(code));
                        } else if (code <= 0x7FFU) {
                            out.push_back(static_cast<char>(0xC0U | (code >> 6U)));
                            out.push_back(static_cast<char>(0x80U | (code & 0x3FU)));
                        } else if (code <= 0xFFFFU) {
                            out.push_back(static_cast<char>(0xE0U | (code >> 12U)));
                            out.push_back(static_cast<char>(0x80U | ((code >> 6U) & 0x3FU)));
                            out.push_back(static_cast<char>(0x80U | (code & 0x3FU)));
                        } else {
                            out.push_back(static_cast<char>(0xF0U | (code >> 18U)));
                            out.push_back(static_cast<char>(0x80U | ((code >> 12U) & 0x3FU)));
                            out.push_back(static_cast<char>(0x80U | ((code >> 6U) & 0x3FU)));
                            out.push_back(static_cast<char>(0x80U | (code & 0x3FU)));
                        }
                        break;
                    }
                    default:
                        return set_error("invalid escape sequence");
                }
            } else {
                out.push_back(static_cast<char>(uc));
                ++pos_;
            }
        }
        return set_error("unterminated string");
    }

    bool parse_number(JsonValue& out) {
        const std::size_t start = pos_;
        if (input_[pos_] == '-') {
            ++pos_;
        }
        if (pos_ >= input_.size() || !std::isdigit(static_cast<unsigned char>(input_[pos_]))) {
            return set_error("invalid number");
        }
        if (input_[pos_] == '0') {
            ++pos_;
        } else {
            while (pos_ < input_.size() && std::isdigit(static_cast<unsigned char>(input_[pos_]))) {
                ++pos_;
            }
        }

        bool is_float = false;
        if (pos_ < input_.size() && input_[pos_] == '.') {
            is_float = true;
            ++pos_;
            if (pos_ >= input_.size() || !std::isdigit(static_cast<unsigned char>(input_[pos_]))) {
                return set_error("invalid fractional number");
            }
            while (pos_ < input_.size() && std::isdigit(static_cast<unsigned char>(input_[pos_]))) {
                ++pos_;
            }
        }
        if (pos_ < input_.size() && (input_[pos_] == 'e' || input_[pos_] == 'E')) {
            is_float = true;
            ++pos_;
            if (pos_ < input_.size() && (input_[pos_] == '+' || input_[pos_] == '-')) {
                ++pos_;
            }
            if (pos_ >= input_.size() || !std::isdigit(static_cast<unsigned char>(input_[pos_]))) {
                return set_error("invalid exponent in number");
            }
            while (pos_ < input_.size() && std::isdigit(static_cast<unsigned char>(input_[pos_]))) {
                ++pos_;
            }
        }

        const std::string_view token = input_.substr(start, pos_ - start);
        if (!is_float) {
            std::int64_t ival = 0;
            const auto res = std::from_chars(token.data(), token.data() + token.size(), ival);
            if (res.ec == std::errc() && res.ptr == token.data() + token.size()) {
                out.data = ival;
                return true;
            }
        }

        const std::string tmp(token);
        char* end_ptr = nullptr;
        const double dval = std::strtod(tmp.c_str(), &end_ptr);
        if (end_ptr != tmp.c_str() + tmp.size() || !std::isfinite(dval)) {
            return set_error("number out of range");
        }
        out.data = dval;
        return true;
    }
};

} // namespace

JsonParseResult parse_json(const std::string_view input, const std::size_t max_depth) {
    Parser parser(input, max_depth);
    return parser.parse();
}

} // namespace kestrel::detail

#include "kestrel/instrument_manifest.hpp"

#include "json_parser.hpp"

#include <cctype>
#include <cmath>
#include <fstream>
#include <unordered_set>

namespace kestrel {
namespace {

using detail::JsonArray;
using detail::JsonObject;
using detail::JsonValue;

[[nodiscard]] ManifestLoadResult make_error(
    const ManifestErrorCode code,
    const std::string& message) {
    return ManifestLoadResult{std::nullopt, ManifestError{code, message}};
}

[[nodiscard]] bool get_required_string(
    const JsonValue& obj,
    const std::string_view key,
    std::string& out,
    ManifestError& error) {
    const JsonValue* val = obj.find(key);
    if (val == nullptr) {
        error = ManifestError{ManifestErrorCode::MissingRequiredField, "missing required string field: " + std::string(key)};
        return false;
    }
    const auto* s = std::get_if<std::string>(&val->data);
    if (s == nullptr) {
        error = ManifestError{ManifestErrorCode::InvalidFieldType, "field must be a string: " + std::string(key)};
        return false;
    }
    if (s->empty()) {
        error = ManifestError{ManifestErrorCode::InvalidFieldValue, "field must not be empty: " + std::string(key)};
        return false;
    }
    out = *s;
    return true;
}

[[nodiscard]] bool get_optional_string(
    const JsonValue& obj,
    const std::string_view key,
    std::string& out,
    ManifestError& error) {
    const JsonValue* val = obj.find(key);
    if (val == nullptr) {
        return true;
    }
    const auto* s = std::get_if<std::string>(&val->data);
    if (s == nullptr) {
        error = ManifestError{ManifestErrorCode::InvalidFieldType, "field must be a string: " + std::string(key)};
        return false;
    }
    out = *s;
    return true;
}

[[nodiscard]] bool get_optional_float(
    const JsonValue& obj,
    const std::string_view key,
    float& out,
    ManifestError& error) {
    const JsonValue* val = obj.find(key);
    if (val == nullptr) {
        return true;
    }
    const auto d = val->as_double();
    if (!d.has_value() || !std::isfinite(*d)) {
        error = ManifestError{ManifestErrorCode::InvalidFieldType, "field must be a finite number: " + std::string(key)};
        return false;
    }
    const float narrowed = static_cast<float>(*d);
    if (!std::isfinite(narrowed)) {
        error = ManifestError{ManifestErrorCode::InvalidFieldValue, "field overflows float range: " + std::string(key)};
        return false;
    }
    out = narrowed;
    return true;
}

[[nodiscard]] bool get_required_u8_range(
    const JsonValue& obj,
    const std::string_view key,
    const std::uint8_t min_val,
    const std::uint8_t max_val,
    std::uint8_t& out,
    ManifestError& error) {
    const JsonValue* val = obj.find(key);
    if (val == nullptr) {
        error = ManifestError{ManifestErrorCode::MissingRequiredField, "missing required integer field: " + std::string(key)};
        return false;
    }
    const auto* i = std::get_if<std::int64_t>(&val->data);
    if (i == nullptr) {
        error = ManifestError{ManifestErrorCode::InvalidFieldType, "field must be an integer: " + std::string(key)};
        return false;
    }
    if (*i < static_cast<std::int64_t>(min_val) || *i > static_cast<std::int64_t>(max_val)) {
        error = ManifestError{ManifestErrorCode::InvalidFieldValue, "integer out of range for field: " + std::string(key)};
        return false;
    }
    out = static_cast<std::uint8_t>(*i);
    return true;
}

[[nodiscard]] bool get_optional_u64(
    const JsonValue& obj,
    const std::string_view key,
    std::optional<std::uint64_t>& out,
    ManifestError& error) {
    const JsonValue* val = obj.find(key);
    if (val == nullptr) {
        return true;
    }
    const auto* i = std::get_if<std::int64_t>(&val->data);
    if (i == nullptr) {
        error = ManifestError{ManifestErrorCode::InvalidFieldType, "field must be an integer: " + std::string(key)};
        return false;
    }
    if (*i < 0) {
        error = ManifestError{ManifestErrorCode::InvalidFieldValue, "field must be non-negative: " + std::string(key)};
        return false;
    }
    out = static_cast<std::uint64_t>(*i);
    return true;
}

[[nodiscard]] bool is_valid_sha256_hex(const std::string_view s) noexcept {
    if (s.size() != 64U) {
        return false;
    }
    for (const char c : s) {
        if (!std::isxdigit(static_cast<unsigned char>(c))) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool parse_articulation(
    const std::string_view text,
    ArticulationType& out) noexcept {
    if (text == "normal" || text == "Normal") {
        out = ArticulationType::Normal;
        return true;
    }
    if (text == "damper" || text == "Damper") {
        out = ArticulationType::Damper;
        return true;
    }
    if (text == "release" || text == "Release") {
        out = ArticulationType::Release;
        return true;
    }
    if (text == "round_robin" || text == "RoundRobin") {
        out = ArticulationType::RoundRobin;
        return true;
    }
    return false;
}

[[nodiscard]] bool parse_filter_mode(
    const std::string_view text,
    FilterMode& out) noexcept {
    if (text == "low_pass" || text == "LowPass") {
        out = FilterMode::LowPass;
        return true;
    }
    if (text == "high_pass" || text == "HighPass") {
        out = FilterMode::HighPass;
        return true;
    }
    if (text == "band_pass" || text == "BandPass") {
        out = FilterMode::BandPass;
        return true;
    }
    return false;
}

[[nodiscard]] bool get_optional_bool(
    const JsonValue& obj,
    const std::string_view key,
    bool& out,
    ManifestError& error) {
    const JsonValue* val = obj.find(key);
    if (val == nullptr) {
        return true;
    }
    const auto* b = std::get_if<bool>(&val->data);
    if (b == nullptr) {
        error = ManifestError{ManifestErrorCode::InvalidFieldType, "field must be a boolean: " + std::string(key)};
        return false;
    }
    out = *b;
    return true;
}

[[nodiscard]] bool parse_bus(
    const JsonValue& obj,
    BusDefinition& out,
    ManifestError& error) {
    if (!obj.is_object()) {
        error = ManifestError{ManifestErrorCode::InvalidFieldType, "bus entry must be an object"};
        return false;
    }
    if (!get_required_string(obj, "id", out.id, error)) {
        return false;
    }
    if (!get_optional_float(obj, "gain_db", out.gain_db, error) ||
        !get_optional_float(obj, "pan", out.pan, error) ||
        !get_optional_bool(obj, "muted", out.muted, error)) {
        return false;
    }
    if (!std::isfinite(out.gain_db) || out.gain_db < kMinBusGainDb || out.gain_db > kMaxBusGainDb) {
        error = ManifestError{ManifestErrorCode::InvalidFieldValue, "bus gain_db must be in [-96.0, 24.0]"};
        return false;
    }
    if (!std::isfinite(out.pan) || out.pan < -1.0F || out.pan > 1.0F) {
        error = ManifestError{ManifestErrorCode::InvalidFieldValue, "bus pan must be in [-1.0, 1.0]"};
        return false;
    }
    if (const JsonValue* filter_val = obj.find("filter")) {
        if (!filter_val->is_object()) {
            error = ManifestError{ManifestErrorCode::InvalidFieldType, "bus filter must be an object"};
            return false;
        }
        if (!get_optional_bool(*filter_val, "enabled", out.filter.enabled, error) ||
            !get_optional_float(*filter_val, "cutoff_hz", out.filter.cutoff_hz, error) ||
            !get_optional_float(*filter_val, "resonance_q", out.filter.resonance_q, error)) {
            return false;
        }
        std::string mode_str;
        if (!get_optional_string(*filter_val, "mode", mode_str, error)) {
            return false;
        }
        if (!mode_str.empty() && !parse_filter_mode(mode_str, out.filter.mode)) {
            error = ManifestError{ManifestErrorCode::InvalidFieldValue, "invalid bus filter mode: " + mode_str};
            return false;
        }
        if (validate_static_filter_config(out.filter) != FilterErrorCode::None) {
            error = ManifestError{ManifestErrorCode::InvalidFieldValue, "invalid bus filter config"};
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool parse_group(
    const JsonValue& obj,
    GroupDefinition& out,
    ManifestError& error) {
    if (!obj.is_object()) {
        error = ManifestError{ManifestErrorCode::InvalidFieldType, "group entry must be an object"};
        return false;
    }
    if (!get_required_string(obj, "id", out.id, error)) {
        return false;
    }
    if (!get_optional_string(obj, "name", out.name, error)) {
        return false;
    }
    if (out.name.empty()) {
        out.name = out.id;
    }

    std::string art_str;
    if (!get_optional_string(obj, "articulation", art_str, error)) {
        return false;
    }
    if (!art_str.empty() && !parse_articulation(art_str, out.articulation)) {
        error = ManifestError{ManifestErrorCode::InvalidFieldValue, "unsupported articulation: " + art_str};
        return false;
    }

    if (!get_optional_float(obj, "gain_db", out.gain_db, error) ||
        !get_optional_float(obj, "pan", out.pan, error) ||
        !get_optional_string(obj, "output_bus", out.output_bus, error)) {
        return false;
    }
    if (out.pan < -1.0F || out.pan > 1.0F) {
        error = ManifestError{ManifestErrorCode::InvalidFieldValue, "group pan must be in [-1.0, 1.0]"};
        return false;
    }
    return true;
}

[[nodiscard]] bool parse_loop(
    const JsonValue& zone_obj,
    LoopDefinition& out,
    const std::optional<std::uint64_t> frame_count,
    const std::uint64_t sample_start,
    const std::optional<std::uint64_t> sample_end,
    ManifestError& error) {
    const JsonValue* loop_val = zone_obj.find("loop");
    if (loop_val == nullptr) {
        return true;
    }
    if (!loop_val->is_object()) {
        error = ManifestError{ManifestErrorCode::InvalidFieldType, "loop must be an object"};
        return false;
    }
    if (const JsonValue* enabled_val = loop_val->find("enabled")) {
        const auto* b = std::get_if<bool>(&enabled_val->data);
        if (b == nullptr) {
            error = ManifestError{ManifestErrorCode::InvalidFieldType, "loop.enabled must be a boolean"};
            return false;
        }
        out.enabled = *b;
    }
    std::optional<std::uint64_t> start_opt;
    std::optional<std::uint64_t> end_opt;
    if (!get_optional_u64(*loop_val, "start_frame", start_opt, error) ||
        !get_optional_u64(*loop_val, "end_frame", end_opt, error)) {
        return false;
    }
    out.start_frame = start_opt.value_or(0U);
    out.end_frame = end_opt.value_or(0U);

    if (out.enabled) {
        if (out.start_frame >= out.end_frame) {
            error = ManifestError{ManifestErrorCode::InvalidFieldValue, "enabled loop requires start_frame < end_frame"};
            return false;
        }
        if (out.start_frame < sample_start) {
            error = ManifestError{ManifestErrorCode::InvalidFieldValue, "loop.start_frame precedes sample_start"};
            return false;
        }
        if (sample_end.has_value() && out.end_frame > *sample_end) {
            error = ManifestError{ManifestErrorCode::InvalidFieldValue, "loop.end_frame exceeds sample_end"};
            return false;
        }
        if (frame_count.has_value() && out.end_frame > *frame_count) {
            error = ManifestError{ManifestErrorCode::InvalidFieldValue, "loop.end_frame exceeds frame_count"};
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool parse_zone(
    const JsonValue& obj,
    const bool require_relative_paths,
    ZoneDefinition& out,
    ManifestError& error) {
    if (!obj.is_object()) {
        error = ManifestError{ManifestErrorCode::InvalidFieldType, "zone entry must be an object"};
        return false;
    }
    if (!get_required_string(obj, "id", out.id, error) ||
        !get_required_string(obj, "group_id", out.group_id, error) ||
        !get_required_string(obj, "sample_path", out.sample_path, error)) {
        return false;
    }
    if (require_relative_paths && !is_safe_relative_asset_path(out.sample_path)) {
        error = ManifestError{ManifestErrorCode::UnsafeAssetPath, "unsafe or non-relative sample_path: " + out.sample_path};
        return false;
    }

    if (!get_required_u8_range(obj, "key_low", 0U, 127U, out.key_low, error) ||
        !get_required_u8_range(obj, "key_high", 0U, 127U, out.key_high, error) ||
        !get_required_u8_range(obj, "root_key", 0U, 127U, out.root_key, error) ||
        !get_required_u8_range(obj, "velocity_low", 0U, 127U, out.velocity_low, error) ||
        !get_required_u8_range(obj, "velocity_high", 0U, 127U, out.velocity_high, error)) {
        return false;
    }

    if (out.key_low > out.key_high) {
        error = ManifestError{ManifestErrorCode::InvalidFieldValue, "zone key_low > key_high"};
        return false;
    }
    if (out.velocity_low > out.velocity_high) {
        error = ManifestError{ManifestErrorCode::InvalidFieldValue, "zone velocity_low > velocity_high"};
        return false;
    }

    if (!get_optional_float(obj, "gain_db", out.gain_db, error) ||
        !get_optional_float(obj, "tuning_cents", out.tuning_cents, error) ||
        !get_optional_float(obj, "pan", out.pan, error)) {
        return false;
    }
    if (out.pan < -1.0F || out.pan > 1.0F) {
        error = ManifestError{ManifestErrorCode::InvalidFieldValue, "zone pan must be in [-1.0, 1.0]"};
        return false;
    }
    if (out.tuning_cents < kMinTuningCents || out.tuning_cents > kMaxTuningCents) {
        error = ManifestError{ManifestErrorCode::InvalidFieldValue, "zone tuning_cents must be in [-1200.0, 1200.0]"};
        return false;
    }

    std::optional<std::uint64_t> sr_opt;
    std::optional<std::uint64_t> ch_opt;
    std::optional<std::uint64_t> start_opt;
    if (!get_optional_u64(obj, "sample_rate", sr_opt, error) ||
        !get_optional_u64(obj, "channel_count", ch_opt, error) ||
        !get_optional_u64(obj, "frame_count", out.frame_count, error) ||
        !get_optional_u64(obj, "sample_start", start_opt, error) ||
        !get_optional_u64(obj, "sample_end", out.sample_end, error)) {
        return false;
    }
    if (sr_opt.has_value()) {
        if (*sr_opt == 0U || *sr_opt > 384000U) {
            error = ManifestError{ManifestErrorCode::InvalidFieldValue, "zone sample_rate out of range"};
            return false;
        }
        out.sample_rate = static_cast<std::uint32_t>(*sr_opt);
    }
    if (ch_opt.has_value()) {
        if (*ch_opt == 0U || *ch_opt > 64U) {
            error = ManifestError{ManifestErrorCode::InvalidFieldValue, "zone channel_count out of range"};
            return false;
        }
        out.channel_count = static_cast<std::uint16_t>(*ch_opt);
    }
    out.sample_start = start_opt.value_or(0U);
    if (out.frame_count.has_value() && out.sample_start >= *out.frame_count) {
        error = ManifestError{ManifestErrorCode::InvalidFieldValue, "zone sample_start >= frame_count"};
        return false;
    }
    if (out.sample_end.has_value() && out.sample_start >= *out.sample_end) {
        error = ManifestError{ManifestErrorCode::InvalidFieldValue, "zone sample_start >= sample_end"};
        return false;
    }
    if (out.frame_count.has_value() && out.sample_end.has_value() && *out.sample_end > *out.frame_count) {
        error = ManifestError{ManifestErrorCode::InvalidFieldValue, "zone sample_end exceeds frame_count"};
        return false;
    }

    if (!parse_loop(obj, out.loop, out.frame_count, out.sample_start, out.sample_end, error)) {
        return false;
    }

    if (!get_optional_string(obj, "sha256", out.sha256, error)) {
        return false;
    }
    if (!out.sha256.empty() && !is_valid_sha256_hex(out.sha256)) {
        error = ManifestError{ManifestErrorCode::InvalidFieldValue, "zone sha256 must be 64 hex characters"};
        return false;
    }

    return true;
}

} // namespace

bool is_safe_relative_asset_path(const std::string_view path) noexcept {
    if (path.empty()) {
        return false;
    }
    if (path.front() == '/' || path.front() == '\\' ||
        path.back() == '/' || path.back() == '\\') {
        return false;
    }
    if (path.size() >= 2U && std::isalpha(static_cast<unsigned char>(path[0])) && path[1] == ':') {
        return false;
    }

    std::size_t seg_start = 0U;
    for (std::size_t i = 0U; i <= path.size(); ++i) {
        const bool at_end = (i == path.size());
        if (!at_end && static_cast<unsigned char>(path[i]) < 0x20U) {
            return false;
        }
        if (at_end || path[i] == '/' || path[i] == '\\') {
            const std::string_view segment = path.substr(seg_start, i - seg_start);
            if (segment == ".." || segment == ".") {
                return false;
            }
            seg_start = i + 1U;
        }
    }
    return true;
}

ManifestLoadResult parse_instrument_manifest_json(const std::string_view json_text) {
    const detail::JsonParseResult parsed = detail::parse_json(json_text);
    if (!parsed.ok()) {
        return make_error(ManifestErrorCode::InvalidJson, parsed.error);
    }

    const JsonValue& root = *parsed.value;
    if (!root.is_object()) {
        return make_error(ManifestErrorCode::InvalidFieldType, "manifest root must be a JSON object");
    }

    const JsonValue* version_val = root.find("schema_version");
    if (version_val == nullptr) {
        return make_error(ManifestErrorCode::MissingRequiredField, "missing required field: schema_version");
    }
    const auto* version_int = std::get_if<std::int64_t>(&version_val->data);
    if (version_int == nullptr) {
        return make_error(ManifestErrorCode::InvalidFieldType, "schema_version must be an integer");
    }
    if (*version_int != static_cast<std::int64_t>(kCurrentManifestSchemaVersion)) {
        return make_error(ManifestErrorCode::UnsupportedSchemaVersion, "unsupported schema_version");
    }

    InstrumentManifest manifest;
    manifest.schema_version = kCurrentManifestSchemaVersion;

    const JsonValue* inst_val = root.find("instrument");
    if (inst_val == nullptr) {
        return make_error(ManifestErrorCode::MissingRequiredField, "missing required object: instrument");
    }
    if (!inst_val->is_object()) {
        return make_error(ManifestErrorCode::InvalidFieldType, "instrument must be an object");
    }

    ManifestError err;
    if (!get_required_string(*inst_val, "id", manifest.instrument.id, err) ||
        !get_required_string(*inst_val, "name", manifest.instrument.name, err) ||
        !get_optional_string(*inst_val, "author", manifest.instrument.author, err) ||
        !get_optional_string(*inst_val, "version", manifest.instrument.version, err)) {
        return ManifestLoadResult{std::nullopt, err};
    }

    if (const JsonValue* policy_val = root.find("asset_policy")) {
        if (!policy_val->is_object()) {
            return make_error(ManifestErrorCode::InvalidFieldType, "asset_policy must be an object");
        }
        if (const JsonValue* rel_val = policy_val->find("require_relative_paths")) {
            const auto* b = std::get_if<bool>(&rel_val->data);
            if (b == nullptr) {
                return make_error(ManifestErrorCode::InvalidFieldType, "asset_policy.require_relative_paths must be a boolean");
            }
            manifest.asset_policy.require_relative_paths = *b;
        }
        if (!get_optional_string(*policy_val, "provenance", manifest.asset_policy.provenance, err)) {
            return ManifestLoadResult{std::nullopt, err};
        }
    }

    const JsonValue* groups_val = root.find("groups");
    if (groups_val == nullptr) {
        return make_error(ManifestErrorCode::MissingRequiredField, "missing required array: groups");
    }
    const auto* groups_arr = std::get_if<JsonArray>(&groups_val->data);
    if (groups_arr == nullptr) {
        return make_error(ManifestErrorCode::InvalidFieldType, "groups must be an array");
    }

    std::unordered_set<std::string> group_ids;
    manifest.groups.reserve(groups_arr->size());
    for (const JsonValue& g_val : *groups_arr) {
        GroupDefinition group;
        if (!parse_group(g_val, group, err)) {
            return ManifestLoadResult{std::nullopt, err};
        }
        if (!group_ids.insert(group.id).second) {
            return make_error(ManifestErrorCode::DuplicateIdentifier, "duplicate group id: " + group.id);
        }
        manifest.groups.push_back(std::move(group));
    }

    const JsonValue* zones_val = root.find("zones");
    if (zones_val == nullptr) {
        return make_error(ManifestErrorCode::MissingRequiredField, "missing required array: zones");
    }
    const auto* zones_arr = std::get_if<JsonArray>(&zones_val->data);
    if (zones_arr == nullptr) {
        return make_error(ManifestErrorCode::InvalidFieldType, "zones must be an array");
    }

    std::unordered_set<std::string> zone_ids;
    manifest.zones.reserve(zones_arr->size());
    for (const JsonValue& z_val : *zones_arr) {
        ZoneDefinition zone;
        if (!parse_zone(z_val, manifest.asset_policy.require_relative_paths, zone, err)) {
            return ManifestLoadResult{std::nullopt, err};
        }
        if (!zone_ids.insert(zone.id).second) {
            return make_error(ManifestErrorCode::DuplicateIdentifier, "duplicate zone id: " + zone.id);
        }
        if (!group_ids.contains(zone.group_id)) {
            return make_error(ManifestErrorCode::UnknownGroupReference, "zone references unknown group_id: " + zone.group_id);
        }
        manifest.zones.push_back(std::move(zone));
    }

    if (const JsonValue* buses_val = root.find("buses")) {
        const auto* buses_arr = std::get_if<JsonArray>(&buses_val->data);
        if (buses_arr == nullptr) {
            return make_error(ManifestErrorCode::InvalidFieldType, "buses must be an array");
        }
        std::unordered_set<std::string> bus_ids;
        manifest.buses.reserve(buses_arr->size());
        for (const JsonValue& b_val : *buses_arr) {
            BusDefinition bus;
            if (!parse_bus(b_val, bus, err)) {
                return ManifestLoadResult{std::nullopt, err};
            }
            if (!bus_ids.insert(bus.id).second) {
                return make_error(ManifestErrorCode::DuplicateIdentifier, "duplicate bus id: " + bus.id);
            }
            manifest.buses.push_back(std::move(bus));
        }
    }

    return ManifestLoadResult{std::move(manifest), ManifestError{ManifestErrorCode::None, ""}};
}

ManifestLoadResult load_instrument_manifest_file(
    const std::filesystem::path& path,
    const std::size_t max_file_bytes) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return make_error(ManifestErrorCode::IoError, "failed to open manifest file");
    }

    const std::ifstream::pos_type end_pos = file.tellg();
    if (end_pos < 0) {
        return make_error(ManifestErrorCode::IoError, "failed to determine manifest file size");
    }

    const std::uint64_t size_u64 = static_cast<std::uint64_t>(end_pos);
    if (size_u64 > static_cast<std::uint64_t>(max_file_bytes)) {
        return make_error(ManifestErrorCode::InvalidFieldValue, "manifest file exceeds maximum allowed size");
    }

    const std::size_t size = static_cast<std::size_t>(size_u64);
    std::string content(size, '\0');
    file.seekg(0, std::ios::beg);
    if (size > 0U && !file.read(content.data(), static_cast<std::streamsize>(size))) {
        return make_error(ManifestErrorCode::IoError, "failed to read manifest file");
    }

    return parse_instrument_manifest_json(content);
}

} // namespace kestrel

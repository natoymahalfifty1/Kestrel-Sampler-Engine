#include "kestrel/instrument_manifest.hpp"

#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

void require(const bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void test_valid_manifest() {
    const std::string json = R"({
        "schema_version": 1,
        "instrument": {
            "id": "kestrel_test_piano",
            "name": "Kestrel Test Piano",
            "author": "Kestrel",
            "version": "0.1.0"
        },
        "asset_policy": {
            "require_relative_paths": true,
            "provenance": "local_user_samples"
        },
        "groups": [
            {
                "id": "normal",
                "name": "Normal",
                "articulation": "normal",
                "gain_db": -6.0,
                "pan": 0.0,
                "output_bus": "bus_1"
            },
            {
                "id": "damper",
                "name": "Damper",
                "articulation": "damper",
                "gain_db": -6.0,
                "pan": 0.0,
                "output_bus": "bus_1"
            }
        ],
        "zones": [
            {
                "id": "c4_v1",
                "group_id": "normal",
                "sample_path": "samples/c4_v1.wav",
                "key_low": 60,
                "key_high": 60,
                "root_key": 60,
                "velocity_low": 1,
                "velocity_high": 24,
                "gain_db": 0.0,
                "tuning_cents": -1.5,
                "pan": 0.1,
                "sample_rate": 48000,
                "channel_count": 2,
                "frame_count": 1000,
                "sample_start": 0,
                "sample_end": 1000,
                "loop": {
                    "enabled": true,
                    "start_frame": 200,
                    "end_frame": 800
                },
                "sha256": "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
            }
        ]
    })";

    const auto res = kestrel::parse_instrument_manifest_json(json);
    require(res.ok(), "valid manifest must parse");
    require(res.manifest->schema_version == 1U, "schema_version mismatch");
    require(res.manifest->groups.size() == 2U, "groups size mismatch");
    require(res.manifest->groups[1].articulation == kestrel::ArticulationType::Damper, "articulation mismatch");
    require(res.manifest->zones.size() == 1U, "zones size mismatch");
    require(res.manifest->zones[0].loop.enabled, "loop must be enabled");
    require(res.manifest->zones[0].loop.end_frame == 800U, "loop end_frame mismatch");
}

void test_schema_version_checks() {
    const std::string v2 = R"({
        "schema_version": 2,
        "instrument": { "id": "a", "name": "A" },
        "groups": [],
        "zones": []
    })";
    const auto res = kestrel::parse_instrument_manifest_json(v2);
    require(!res.ok() && res.error.code == kestrel::ManifestErrorCode::UnsupportedSchemaVersion,
            "schema_version 2 must be rejected");
}

void test_unsafe_asset_paths() {
    require(kestrel::is_safe_relative_asset_path("samples/c4.wav"), "normal relative path must be safe");
    require(!kestrel::is_safe_relative_asset_path(""), "empty path must be rejected");
    require(!kestrel::is_safe_relative_asset_path("/etc/passwd"), "leading slash must be rejected");
    require(!kestrel::is_safe_relative_asset_path("C:\\samples\\c4.wav"), "drive letter must be rejected");
    require(!kestrel::is_safe_relative_asset_path("../c4.wav"), "parent traversal must be rejected");
    require(!kestrel::is_safe_relative_asset_path("samples/../c4.wav"), "nested parent traversal must be rejected");

    const std::string json = R"({
        "schema_version": 1,
        "instrument": { "id": "a", "name": "A" },
        "groups": [{ "id": "g1" }],
        "zones": [{
            "id": "z1",
            "group_id": "g1",
            "sample_path": "../secret.wav",
            "key_low": 60,
            "key_high": 60,
            "root_key": 60,
            "velocity_low": 1,
            "velocity_high": 127
        }]
    })";
    const auto res = kestrel::parse_instrument_manifest_json(json);
    require(!res.ok() && res.error.code == kestrel::ManifestErrorCode::UnsafeAssetPath,
            "traversal sample_path must be rejected");
}

void test_invalid_ranges_and_references() {
    // key_low > key_high
    {
        const std::string json = R"({
            "schema_version": 1,
            "instrument": { "id": "a", "name": "A" },
            "groups": [{ "id": "g1" }],
            "zones": [{
                "id": "z1",
                "group_id": "g1",
                "sample_path": "a.wav",
                "key_low": 70,
                "key_high": 60,
                "root_key": 60,
                "velocity_low": 1,
                "velocity_high": 127
            }]
        })";
        const auto res = kestrel::parse_instrument_manifest_json(json);
        require(!res.ok() && res.error.code == kestrel::ManifestErrorCode::InvalidFieldValue,
                "key_low > key_high must be rejected");
    }

    // Unknown group_id
    {
        const std::string json = R"({
            "schema_version": 1,
            "instrument": { "id": "a", "name": "A" },
            "groups": [{ "id": "g1" }],
            "zones": [{
                "id": "z1",
                "group_id": "missing_group",
                "sample_path": "a.wav",
                "key_low": 60,
                "key_high": 60,
                "root_key": 60,
                "velocity_low": 1,
                "velocity_high": 127
            }]
        })";
        const auto res = kestrel::parse_instrument_manifest_json(json);
        require(!res.ok() && res.error.code == kestrel::ManifestErrorCode::UnknownGroupReference,
                "unknown group_id must be rejected");
    }
}

void test_malformed_json() {
    const auto res1 = kestrel::parse_instrument_manifest_json("{ invalid");
    require(!res1.ok() && res1.error.code == kestrel::ManifestErrorCode::InvalidJson,
            "malformed JSON must fail with InvalidJson");

    const auto res2 = kestrel::parse_instrument_manifest_json("{} trailing");
    require(!res2.ok() && res2.error.code == kestrel::ManifestErrorCode::InvalidJson,
            "trailing garbage must fail with InvalidJson");

    // Duplicate object key rejected
    const std::string dup_key = R"({
        "schema_version": 1,
        "schema_version": 1,
        "instrument": { "id": "a", "name": "A" },
        "groups": [],
        "zones": []
    })";
    const auto res3 = kestrel::parse_instrument_manifest_json(dup_key);
    require(!res3.ok() && res3.error.code == kestrel::ManifestErrorCode::InvalidJson,
            "duplicate JSON key must be rejected");

    // Nesting depth > 64 rejected
    std::string deep(70U, '[');
    deep.append(70U, ']');
    const auto res4 = kestrel::parse_instrument_manifest_json(deep);
    require(!res4.ok() && res4.error.code == kestrel::ManifestErrorCode::InvalidJson,
            "excessive JSON nesting must be rejected");

    // Unpaired UTF-16 surrogate rejected
    const std::string bad_surrogate = R"({
        "schema_version": 1,
        "instrument": { "id": "a", "name": "\uD834" },
        "groups": [],
        "zones": []
    })";
    const auto res5 = kestrel::parse_instrument_manifest_json(bad_surrogate);
    require(!res5.ok() && res5.error.code == kestrel::ManifestErrorCode::InvalidJson,
            "unpaired UTF-16 surrogate must be rejected");
}

void test_duplicates_loop_and_sha256() {
    // Duplicate group id
    {
        const std::string json = R"({
            "schema_version": 1,
            "instrument": { "id": "a", "name": "A" },
            "groups": [{ "id": "g1" }, { "id": "g1" }],
            "zones": []
        })";
        const auto res = kestrel::parse_instrument_manifest_json(json);
        require(!res.ok() && res.error.code == kestrel::ManifestErrorCode::DuplicateIdentifier,
                "duplicate group id must be rejected");
    }

    // Loop end_frame > sample_end
    {
        const std::string json = R"({
            "schema_version": 1,
            "instrument": { "id": "a", "name": "A" },
            "groups": [{ "id": "g1" }],
            "zones": [{
                "id": "z1",
                "group_id": "g1",
                "sample_path": "a.wav",
                "key_low": 60,
                "key_high": 60,
                "root_key": 60,
                "velocity_low": 1,
                "velocity_high": 127,
                "sample_start": 100,
                "sample_end": 500,
                "loop": { "enabled": true, "start_frame": 200, "end_frame": 600 }
            }]
        })";
        const auto res = kestrel::parse_instrument_manifest_json(json);
        require(!res.ok() && res.error.code == kestrel::ManifestErrorCode::InvalidFieldValue,
                "loop.end_frame > sample_end must be rejected");
    }

    // Invalid sha256
    {
        const std::string json = R"({
            "schema_version": 1,
            "instrument": { "id": "a", "name": "A" },
            "groups": [{ "id": "g1" }],
            "zones": [{
                "id": "z1",
                "group_id": "g1",
                "sample_path": "a.wav",
                "key_low": 60,
                "key_high": 60,
                "root_key": 60,
                "velocity_low": 1,
                "velocity_high": 127,
                "sha256": "not_a_valid_sha256"
            }]
        })";
        const auto res = kestrel::parse_instrument_manifest_json(json);
        require(!res.ok() && res.error.code == kestrel::ManifestErrorCode::InvalidFieldValue,
                "invalid sha256 must be rejected");
    }

    // Trailing slash or dot segment in asset path
    require(!kestrel::is_safe_relative_asset_path("samples/"), "trailing slash must be rejected");
    require(!kestrel::is_safe_relative_asset_path("./a.wav"), "dot segment must be rejected");

    // Finite JSON double overflowing float range rejected
    {
        const std::string json = R"({
            "schema_version": 1,
            "instrument": { "id": "a", "name": "A" },
            "groups": [{ "id": "g1", "gain_db": 1e300 }],
            "zones": []
        })";
        const auto res = kestrel::parse_instrument_manifest_json(json);
        require(!res.ok() && res.error.code == kestrel::ManifestErrorCode::InvalidFieldValue,
                "finite double overflowing float must be rejected");
    }
    {
        const std::string json = R"({
            "schema_version": 1,
            "instrument": { "id": "a", "name": "A" },
            "groups": [{ "id": "g1" }],
            "zones": [{
                "id": "z1",
                "group_id": "g1",
                "sample_path": "a.wav",
                "key_low": 60,
                "key_high": 60,
                "root_key": 60,
                "velocity_low": 1,
                "velocity_high": 127,
                "tuning_cents": -1e300
            }]
        })";
        const auto res = kestrel::parse_instrument_manifest_json(json);
        require(!res.ok() && res.error.code == kestrel::ManifestErrorCode::InvalidFieldValue,
                "negative finite double overflowing float must be rejected");
    }

    // tuning_cents outside [-1200, 1200] rejected
    {
        const std::string json = R"({
            "schema_version": 1,
            "instrument": { "id": "a", "name": "A" },
            "groups": [{ "id": "g1" }],
            "zones": [{
                "id": "z1",
                "group_id": "g1",
                "sample_path": "a.wav",
                "key_low": 60,
                "key_high": 60,
                "root_key": 60,
                "velocity_low": 1,
                "velocity_high": 127,
                "tuning_cents": 1201.0
            }]
        })";
        const auto res = kestrel::parse_instrument_manifest_json(json);
        require(!res.ok() && res.error.code == kestrel::ManifestErrorCode::InvalidFieldValue,
                "tuning_cents > 1200 must be rejected");
    }
}

} // namespace

int main() {
    try {
        test_valid_manifest();
        test_schema_version_checks();
        test_unsafe_asset_paths();
        test_invalid_ranges_and_references();
        test_malformed_json();
        test_duplicates_loop_and_sha256();
        std::cout << "All InstrumentManifest tests passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "TEST FAILURE: " << error.what() << '\n';
        return 1;
    }
}

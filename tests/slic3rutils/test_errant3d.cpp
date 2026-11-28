#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <nlohmann/json.hpp>
#include <future>
#include <mutex>
#include <thread>
#include "slic3r/Utils/Errant3DCore.hpp"
#include "slic3r/Utils/Errant3DCommunity.hpp"
#include "libslic3r/LifecycleEvents.hpp"

using namespace Slic3r::Errant3D;
using nlohmann::json;

TEST_CASE("Community compatibility uses the derived engine version rather than the Bambu preset schema version", "[Errant3D][community]")
{
    const auto engine = Slic3r::Semver::parse(SoftFever_VERSION);
    REQUIRE(engine.has_value());
    CHECK(Community::slicer_compatible("2.3.0"));
    CHECK_FALSE(Community::slicer_compatible(std::to_string(engine->maj()) + "." +
                                           std::to_string(engine->min() + 1) + ".0"));
    CHECK_FALSE(Community::slicer_compatible(""));
    CHECK_FALSE(Community::slicer_compatible("not-a-version"));
}

TEST_CASE("Community downloads cannot redirect bearer credentials to arbitrary URLs", "[Errant3D][community]")
{
    const std::string id = "550e8400-e29b-41d4-a716-446655440000";
    CHECK(Community::file_path(id, id) == "/api/community/items/" + id + "/files/" + id);
    for (const auto& invalid : {"https://evil.test/file", "../file", "//evil.test", "550e8400-e29b-41d4-a716-44665544000/",
                                "------------------------------------"})
        CHECK_THROWS(Community::file_path(id, invalid));
}

TEST_CASE("Native community subscriptions do not overwrite browser notes or previous installation markers", "[Errant3D][community]")
{
    CHECK(Community::subscription_payload() == json::object());
    const auto receipt = Community::subscription_payload("550e8400-e29b-41d4-a716-446655440000");
    CHECK(receipt["installed_release_id"] == "550e8400-e29b-41d4-a716-446655440000");
    CHECK_FALSE(receipt.contains("metadata"));
    CHECK_THROWS(Community::subscription_payload("not-a-release"));
}

TEST_CASE("Community packages select only installable matching-platform releases and verify bytes", "[Errant3D][community]")
{
    const auto file = [](const char* role, const char* target) {
        return json{{"role", role}, {"target", target}, {"size", 3},
                    {"sha256", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"}};
    };
    json files = json::array({file("texture", "win_x86_64"), file("generated", "any"), file("plugin", "linux_x86_64"),
                              file("plugin", "win_x86_64")});
    CHECK(Community::select_package(files, "win_x86_64")["target"] == "win_x86_64");
    CHECK(Community::select_package(files, "macosx_arm64")["role"] == "generated");
    CHECK_NOTHROW(Community::verify_package(files[3], "abc"));
    CHECK_THROWS(Community::verify_package(files[3], "abd"));
    CHECK_THROWS(Community::verify_package(files[3], "abcd"));
    files.push_back(file("plugin", "win_x86_64"));
    CHECK_THROWS(Community::select_package(files, "win_x86_64"));
    CHECK_THROWS(Community::select_package(json::array({file("texture", "any")}), "win_x86_64"));
    CHECK_FALSE(Community::compatible_target("win_arm64", "win_x86_64"));
    CHECK(Community::compatible_target("macosx_universal", "macosx_arm64"));
    CHECK(Community::select_package(json::array({file("generated", "any"), file("plugin", "any"),
                                                file("plugin", "win_x86_64")}), "win_x86_64")["target"] == "win_x86_64");
    auto oversized = file("plugin", "win_x86_64");
    oversized["size"] = 100 * 1024 * 1024 + 1;
    CHECK_THROWS(Community::verify_package(oversized, "abc"));
}

TEST_CASE("Community bundle conversion preserves opaque numeric and array slices", "[Errant3D][community]")
{
    const auto raw = R"({"type":"process","version":"2.3.0","name":"Fine","print_settings_id":["Fine"],"future":184467440737095516160000,"array":[184467440737095516160000,"x"],"text":"quoted\"name"})";
    const auto values = Community::profile_values(raw, "process");
    CHECK(values.at("type") == "print");
    CHECK(values.at("future") == "184467440737095516160000");
    CHECK(values.at("array") == R"([184467440737095516160000,"x"])");
    CHECK(values.at("text") == "quoted\"name");
    CHECK_THROWS(Community::profile_values(raw, "filament"));
}

TEST_CASE("Community installation receipts survive restart without cross-account acknowledgements", "[Errant3D][community]")
{
    const AccountIdentity identity{"https://one.test", "a"};
    const std::string item = "550e8400-e29b-41d4-a716-446655440000";
    const std::string old_release = "550e8400-e29b-41d4-a716-446655440001";
    const std::string new_release = "550e8400-e29b-41d4-a716-446655440002";
    json state{{"origin", identity.origin}, {"account", identity.account}, {"receipts", json::object()}};
    Community::queue_receipt(state, identity, item, old_release, "1.0.0");
    auto restored = json::parse(state.dump());
    Community::queue_receipt(restored, identity, item, new_release, "1.1.0");
    CHECK_FALSE(Community::acknowledge_receipt(restored, item, old_release));
    CHECK(restored["receipts"][item]["version"] == "1.1.0");
    CHECK_THROWS(Community::queue_receipt(restored, AccountIdentity{"https://two.test", "a"}, item, new_release, "1.1.0"));
    CHECK_THROWS(Community::queue_receipt(restored, AccountIdentity{"https://one.test", "b"}, item, new_release, "1.1.0"));
    CHECK(Community::acknowledge_receipt(restored, item, new_release));
    CHECK(restored["receipts"].empty());
}

TEST_CASE("Saved native edits preserve opaque remote members byte for byte", "[Errant3D]")
{
    const std::string shadow = R"({"name":"Private PLA","inherits":"Custom Parent","temperature":["210"],"future":{"large":18446744073709551615,"huge":184467440737095516160000,"array":[1,{"quoted":"},[\""}]},"opaque":[true,null,1.230000e+04]})";
    const auto before = R"({"name":"Private PLA","inherits":"Custom Parent","temperature":["210"],"removed":["old"]})";
    const auto saved = R"({"name":"Private PLA","inherits":"Custom Parent","temperature":["215"]})";
    const auto result = raw_members(overlay(shadow, before, saved));
    const auto original = raw_members(shadow);
    CHECK(result.at("future") == original.at("future"));
    CHECK(result.at("opaque") == original.at("opaque"));
    CHECK(result.at("inherits") == original.at("inherits"));
    CHECK(result.at("temperature") == R"(["215"])");
    CHECK_FALSE(result.count("removed"));
}

TEST_CASE("JSON change pages preserve immutable snapshot numeric lexemes", "[Errant3D]")
{
    const auto values = raw_array(R"([{"preset":{"raw_config":{"unknown":184467440737095516160000}}},{"preset":{"raw_config":{"unknown":1.230000e+04}}}])");
    REQUIRE(values.size() == 2);
    CHECK(raw_members(raw_members(values[0]).at("preset")).at("raw_config") == R"({"unknown":184467440737095516160000})");
    CHECK(raw_members(raw_members(values[1]).at("preset")).at("raw_config") == R"({"unknown":1.230000e+04})");
    CHECK_THROWS(raw_members(R"({"same":1,"same":2})"));
}

TEST_CASE("Cumulative local saved deltas preserve a queued remote head", "[Errant3D]")
{
    const auto baseline = R"({"flow":["1.0"],"temperature":["210"],"inherits":"Parent"})";
    const auto remote = R"({"flow":["1.0"],"temperature":["220"],"inherits":"Parent","future":184467440737095516160000})";
    const auto saved_twice = R"({"flow":["1.1"],"temperature":["210"],"inherits":"Parent","color":["#123456"]})";
    const auto merged = raw_members(overlay(remote, baseline, saved_twice));
    CHECK(merged.at("temperature") == R"(["220"])");
    CHECK(merged.at("flow") == R"(["1.1"])");
    CHECK(merged.at("color") == R"(["#123456"])");
    CHECK(merged.at("future") == "184467440737095516160000");
}

TEST_CASE("Origins reject credential injection redirects and implicit insecure development", "[Errant3D]")
{
    const auto origin = GENERATE("http://example.test", "https://user:pass@example.test",
        "https://example.test/api", "https://example.test?token=x", "https://example.test#x",
        "https://example.test\\@evil.test", "http://localhost", "https://example.test:0",
        "https://example.test:65536", "https://example.test/\r\n");
    CHECK_THROWS(canonical_origin(origin));
}

TEST_CASE("Explicit development allows only loopback HTTP origins", "[Errant3D]")
{
    CHECK(canonical_origin("http://localhost:8000", true) == "http://localhost:8000");
    CHECK(canonical_origin("http://127.0.0.1:8000", true) == "http://127.0.0.1:8000");
    CHECK(canonical_origin("http://[::1]:8000", true) == "http://[::1]:8000");
    CHECK_THROWS(canonical_origin("http://localhost.evil.test:8000", true));
    CHECK_THROWS(canonical_origin("http://127.0.0.2:8000", true));
    CHECK(canonical_origin("https://EXAMPLE.test:443/") == "https://example.test");
}

TEST_CASE("Retry journals retain logical operations across restart and relink", "[Errant3D]")
{
    json manifest = {{"entries", {{"preset", {{"revision", 0}}}}}, {"outbox", json::array()}};
    enqueue_operation(manifest, "preset", "Private PLA", R"({"x":18446744073709551615})", false);
    const auto original = manifest["outbox"][0];
    auto restarted = json::parse(manifest.dump());
    CHECK(restarted["outbox"][0] == original);
    enqueue_operation(restarted, "preset", "Private PLA", R"({"x":2})", false);
    CHECK(restarted["outbox"][1]["operation_id"] != original["operation_id"]);
    CHECK(restarted["outbox"][0] == original);
    CHECK(original.at("create").get<bool>());
    CHECK_FALSE(restarted["outbox"][1].at("create").get<bool>());
    CHECK_FALSE(acknowledge_operation(restarted, "unrelated"));
    CHECK(acknowledge_operation(restarted, original["operation_id"]));
    REQUIRE(restarted["outbox"].size() == 1);
    CHECK(restarted["outbox"][0]["raw"] == R"({"x":2})");
}

TEST_CASE("Account and origin namespaces never share queued preset deletions", "[Errant3D]")
{
    const auto account_a = namespace_key("https://one.test", "a");
    CHECK(account_a != namespace_key("https://one.test", "b"));
    CHECK(account_a != namespace_key("https://two.test", "a"));
    CHECK(namespace_key("https://one.test", "a") == account_a);
    json manifest = {{"entries", {{"preset", {{"revision", 7}}}}}, {"outbox", json::array()}};
    enqueue_operation(manifest, "preset", "Deleted PLA", "", true);
    const auto restored = json::parse(manifest.dump());
    REQUIRE(restored["outbox"].size() == 1);
    CHECK(restored["outbox"][0]["deleted"].get<bool>());
    CHECK(restored["outbox"][0]["base_revision"] == 7);
    CHECK(incoming_blocked(true, true, false));
    CHECK(incoming_blocked(false, false, true));
    CHECK_FALSE(incoming_blocked(true, false, false));
}

TEST_CASE("Only saved user filament presets qualify for automatic sync", "[Errant3D]")
{
    CHECK(syncable_filament(true, true, false, false, false));
    CHECK_FALSE(syncable_filament(false, true, false, false, false));
    CHECK_FALSE(syncable_filament(true, false, false, false, false));
    CHECK_FALSE(syncable_filament(true, true, true, false, false));
    CHECK_FALSE(syncable_filament(true, true, false, true, false));
    CHECK_FALSE(syncable_filament(true, true, false, false, true));
}

TEST_CASE("PKCE uses the standard S256 challenge representation", "[Errant3D]")
{
    CHECK(pkce_challenge("dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk") ==
          "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM");
    CHECK(pkce_verifier().size() == 43);
}

TEST_CASE("Native preset lifecycle observation does not replace plugin dispatch", "[Errant3D]")
{
    using namespace Slic3r;
    struct ResetHooks {
        ~ResetHooks() { set_native_lifecycle_hook_fn({}); set_lifecycle_hook_fn({}); }
    } reset;
    int native_calls = 0, plugin_calls = 0;
    set_native_lifecycle_hook_fn([&](LifecycleEvent event, const LifecycleEventContext&) {
        if (event == LifecycleEvent::PresetDeleted) ++native_calls;
    });
    set_lifecycle_hook_fn([&](LifecycleEvent event, const LifecycleEventContext&) {
        if (event == LifecycleEvent::PresetDeleted) ++plugin_calls;
    });
    fire_lifecycle_event(LifecycleEvent::PresetDeleted, {});
    CHECK(native_calls == 1);
    CHECK(plugin_calls == 1);
    set_lifecycle_hook_fn({});
    fire_lifecycle_event(LifecycleEvent::PresetDeleted, {});
    CHECK(native_calls == 2);
    CHECK(plugin_calls == 1);
}

TEST_CASE("A queued private upload rejects another linked account at the same origin", "[Errant3D]")
{
    std::mutex mutex;
    AccountIdentity current{"https://one.test", "account-a"};
    const AccountIdentity queued = current;
    {
        std::lock_guard<std::mutex> lock(mutex);
        current.account = "account-b";
    }
    CHECK_THROWS(AccountLease(mutex, queued, current));
    current = {"https://two.test", "account-a"};
    CHECK_THROWS(AccountLease(mutex, queued, current));
    CHECK_THROWS(AccountLease(mutex, {}, current));
}

TEST_CASE("A linked account cannot switch between private file transfer and job creation", "[Errant3D]")
{
    std::mutex mutex;
    AccountIdentity current{"https://one.test", "account-a"};
    const AccountIdentity queued = current;
    std::promise<bool> switch_acquired;
    auto attempted = switch_acquired.get_future();
    std::thread relink;
    AccountIdentity file_account, job_account;
    bool switched_during_upload = false;
    {
        AccountLease upload_and_job(mutex, queued, current);
        file_account = current;
        relink = std::thread([&] {
            std::unique_lock<std::mutex> lock(mutex, std::try_to_lock);
            switch_acquired.set_value(lock.owns_lock());
            if (!lock.owns_lock()) lock.lock();
            current.account = "account-b";
        });
        switched_during_upload = attempted.get();
        job_account = current;
    }
    relink.join();
    CHECK_FALSE(switched_during_upload);
    CHECK(file_account == queued);
    CHECK(job_account == queued);
    CHECK(current.account == "account-b");
}

TEST_CASE("Remote filament snapshots cannot carry printer or process identities", "[Errant3D]")
{
    const auto conflicting = GENERATE("printer_settings_id", "print_settings_id");
    auto fields = raw_members(R"({"version":"1.0.0","filament_settings_id":["Private PLA"]})");
    REQUIRE(valid_filament_identity(fields));
    fields[conflicting] = R"("Protected preset")";
    CHECK_FALSE(valid_filament_identity(fields));
}

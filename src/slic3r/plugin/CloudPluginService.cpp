#include "CloudPluginService.hpp"
#include "PluginDescriptor.hpp"
#include "slic3r/Utils/Errant3DCommunity.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Semver.hpp"
#include "libslic3r/libslic3r.h"
#include "libslic3r/Utils.hpp"
#include <boost/filesystem.hpp>
#include <boost/nowide/fstream.hpp>
#include <set>
#include <stdexcept>
#include <wx/datetime.h>

namespace Slic3r {
namespace {
using json = nlohmann::json;
std::string item_path(const std::string& id)
{
    if (!is_uuid(id)) throw std::runtime_error("Invalid community item identity");
    return "/api/community/items/" + id;
}

std::string platform()
{
#ifdef _WIN32
#ifdef _M_ARM64
    return "win_arm64";
#else
    return "win_x86_64";
#endif
#elif defined(__APPLE__)
#ifdef __aarch64__
    return "macosx_arm64";
#else
    return "macosx_x86_64";
#endif
#else
#ifdef __aarch64__
    return "linux_arm64";
#else
    return "linux_x86_64";
#endif
#endif
}

void check_item(const json& item)
{
    const auto minimum = item.at("minimum_slicer_version").get<std::string>();
    if (minimum.empty()) throw std::runtime_error("Missing community slicer compatibility version");
    if (!Errant3D::Community::slicer_compatible(minimum))
        throw std::runtime_error("This community item requires a newer slicer version");

}

boost::filesystem::path receipt_path(const Errant3D::AccountIdentity& identity)
{
    const auto directory = boost::filesystem::path(data_dir()) / "errant3d" / "community-receipts";
    boost::filesystem::create_directories(directory);
    return directory / (Errant3D::namespace_key(identity.origin, identity.account) + ".json");
}

json load_receipts(const Errant3D::AccountIdentity& identity)
{
    const auto path = receipt_path(identity);
    if (!boost::filesystem::exists(path))
        return {{"origin", identity.origin}, {"account", identity.account}, {"receipts", json::object()}};
    boost::nowide::ifstream stream(path.string(), std::ios::binary);
    if (!stream) throw std::runtime_error("Cannot read community installation receipts");
    auto state = json::parse(stream);
    if (state.at("origin") != identity.origin || state.at("account") != identity.account || !state.at("receipts").is_object())
        throw std::runtime_error("Community receipt account mismatch");
    return state;
}

void save_receipts(const Errant3D::AccountIdentity& identity, const json& state)
{
    if (write_file_atomically(receipt_path(identity).string(), state.dump(), true))
        throw std::runtime_error("Cannot persist community installation receipts");
}

json release(Errant3D::Client::Session& session, const json& item, const std::string& version)
{
    check_item(item);
    const auto id = item.at("id").get<std::string>();
    const auto detail = session.request("GET", item_path(id)).json();
    if (detail.at("id") != id || detail.at("kind") != item.at("kind"))
        throw std::runtime_error("Community release item identity mismatch");
    check_item(detail);
    std::string rid = item.value("published_release_id", "");
    if (!version.empty()) {
        rid.clear();
        for (const auto& entry : detail.at("releases"))
            if (entry.value("version", "") == version && entry.contains("published_at") && !entry["published_at"].is_null())
                rid = entry.at("id").get<std::string>();
    }
    if (!is_uuid(rid)) throw std::runtime_error("Published community release not found");
    auto result = session.request("GET", item_path(id) + "/releases/" + rid).json();
    if (result.at("id") != rid || (!version.empty() && result.at("version") != version) ||
        !Semver::parse(result.at("version").get<std::string>()) ||
        !result.contains("published_at") || result["published_at"].is_null() ||
        !result.contains("review") || !result["review"].is_object() || !result["review"].value("passed", false))
        throw std::runtime_error("Community release metadata is invalid or unpublished");
    return result;
}
}

namespace Errant3D::Community {
std::string account_namespace()
{
    auto& client = Client::instance();
    if (!client.linked()) return {};
    const auto identity = client.identity();
    return "errant3d-" + namespace_key(identity.origin, identity.account);
}

std::vector<json> items(Client::Session& session, const std::string& kind, const std::string& view)
{
    if ((kind != "plugin" && kind != "bundle") || (view != "subscribed" && view != "mine" && view != "explore"))
        throw std::runtime_error("Invalid community catalog query");
    std::vector<json> result;
    for (size_t offset = 0; ; offset += 100) {
        const auto page = session.request("GET", "/api/community/items?kind=" + kind + "&view=" + view +
                                         "&os=" + platform() + "&limit=100&offset=" + std::to_string(offset)).json();
        const auto& rows = page.at("items");
        if (!rows.is_array()) throw std::runtime_error("Invalid community catalog");
        for (const auto& row : rows) {
            if (!is_uuid(row.at("id").get<std::string>()) || row.at("kind") != kind)
                throw std::runtime_error("Invalid community catalog identity");
            result.push_back(row);
        }
        if (rows.empty() || result.size() >= page.at("total").get<size_t>()) break;
        if (offset > 100000) throw std::runtime_error("Community catalog exceeds limit");
    }
    return result;
}

int subscribed_bundles(std::vector<std::pair<std::string, std::string>>& bundles)
{
    bundles.clear();
    try {
        auto& client = Client::instance();
        auto session = client.session(client.identity());
        for (const auto& item : items(session, "bundle", "subscribed"))
            if (!item["published_release_id"].is_null())
                bundles.emplace_back(item.at("id").get<std::string>(), item.at("version").get<std::string>());
        return 0;
    } catch (...) { return -1; }
}

int shared_bundle(const std::string& id, std::map<std::string, std::map<std::string, std::string>>& presets,
                  BundleMetadata& metadata, std::string* release_id)
{
    try {
        auto& client = Client::instance();
        auto session = client.session(client.identity());
        const auto item = session.request("GET", item_path(id)).json();
        if (item.at("id") != id || item.at("kind") != "bundle" || item.at("subscription").is_null())
            throw std::runtime_error("Bundle is not subscribed");
        const auto published = release(session, item, "");
        std::map<std::string, std::map<std::string, std::string>> parsed;
        for (const auto& profile : published.at("profiles")) {
            const auto raw = profile.at("raw_config").get<std::string>();
            const auto type = profile.at("type").get<std::string>();
            auto values = profile_values(raw, type);
            const auto name = profile.at("name").get<std::string>();
            values["name"] = name;
            values["type"] = type == "process" ? "print" : type;
            values["setting_id"] = profile.at("id").get<std::string>();
            values["user_id"] = "bundle:" + id;
            values["updated_time"] = std::to_string(profile.at("revision").get<long long>());
            if (!parsed.emplace(name, std::move(values)).second)
                throw std::runtime_error("Duplicate profile name in community bundle");
        }
        metadata.id = id;
        metadata.name = item.at("name").get<std::string>();
        metadata.description = item.value("description", "");
        metadata.author = item.at("creator").value("username", "");
        metadata.version = published.at("version").get<std::string>();
        metadata.is_subscribed = true;
        if (release_id) *release_id = published.at("id").get<std::string>();
        presets = std::move(parsed);
        return 0;
    } catch (...) { return -1; }
}

bool unsubscribe(const std::string& id)
{
    try {
        auto& client = Client::instance();
        const auto identity = client.identity();
        auto session = client.session(identity);
        auto receipts = load_receipts(identity);
        receipts["receipts"].erase(id);
        save_receipts(identity, receipts);
        session.request("DELETE", item_path(id) + "/subscription");
        return true;
    } catch (...) { return false; }
}

bool bundle_installed(const PresetBundle& bundle, const std::string& id,
                      const std::map<std::string, std::map<std::string, std::string>>& profiles)
{
    if (profiles.empty()) return false;
    for (const auto& [name, values] : profiles) {
        const auto type = values.at("type");
        const auto& collection = type == "print" ? bundle.prints : type == "filament" ? bundle.filaments : bundle.printers;
        const auto canonical = get_preset_canonical_name(name, PresetOrigin(PresetOrigin::Kind::SubscribedBundle, id));
        const auto* preset = collection.find_preset(canonical, false);
        if (!preset || !preset->is_from_bundle() || preset->bundle_id != id ||
            !boost::filesystem::is_regular_file(preset->file))
            return false;
    }
    return true;
}

bool acknowledge_bundle(Client::Session& session, const AccountIdentity& identity, const std::string& id,
                        const std::string& release, const std::string& version)
{
    try {
        auto receipts = load_receipts(identity);
        queue_receipt(receipts, identity, id, release, version);
        save_receipts(identity, receipts);
        session.request("PUT", item_path(id) + "/subscription",
            subscription_payload(release).dump());
        acknowledge_receipt(receipts, id, release);
        save_receipts(identity, receipts);
        return true;
    } catch (...) { return false; }
}

void retry_bundle_receipts(PresetBundle& bundle, const AppConfig& config)
{
    auto& client = Client::instance();
    const auto identity = client.identity();
    auto session = client.session(identity);
    auto receipts = load_receipts(identity);
    const auto scope = "errant3d-" + namespace_key(identity.origin, identity.account);
    const auto pending = receipts.at("receipts");
    for (const auto& [uuid, receipt] : pending.items()) {
        bool installed = false;
        {
            bundle.bundles.ReadLock();
            ScopeGuard unlock([&bundle] { bundle.bundles.ReadUnlock(); });
            const auto metadata = bundle.bundles.m_bundles.find(uuid);
            if (metadata != bundle.bundles.m_bundles.end())
                installed = metadata->second.is_subscribed && metadata->second.version == receipt.at("version") &&
                            boost::filesystem::is_regular_file(metadata->second.path);
        }
        if (!installed || config.get("errant3d_bundle_owner_" + uuid) != scope) continue;
        const auto release_id = receipt.at("release_id").get<std::string>();
        if (!is_uuid(release_id)) throw std::runtime_error("Invalid pending community bundle release");
        session.request("PUT", item_path(uuid) + "/subscription",
            subscription_payload(release_id).dump());
        acknowledge_receipt(receipts, uuid, release_id);
        save_receipts(identity, receipts);
    }
}
}

// The legacy agent remains a compatibility handle only. Community operations never use its credentials.
void CloudPluginService::set_cloud_agent(std::shared_ptr<OrcaCloudServiceAgent> agent) { m_orca_agent = std::move(agent); }
std::shared_ptr<OrcaCloudServiceAgent> CloudPluginService::get_cloud_agent() const { return m_orca_agent; }
bool CloudPluginService::can_fetch_cloud_plugins() const { return Errant3D::Client::instance().linked(); }

bool CloudPluginService::fetch_manifests_into_descriptors(std::vector<PluginDescriptor>& descriptors,
                                                         std::vector<std::string>& not_found,
                                                         std::vector<std::string>& unauthorized) const
{
    descriptors.clear(); not_found.clear(); unauthorized.clear();
    try {
        auto& client = Errant3D::Client::instance();
        auto session = client.session(client.identity());
        auto catalog = Errant3D::Community::items(session, "plugin", "subscribed");
        const auto mine = Errant3D::Community::items(session, "plugin", "mine");
        catalog.insert(catalog.end(), mine.begin(), mine.end());
        std::set<std::string> seen;
        for (const auto& item : catalog) {
            const auto uuid = item.at("id").get<std::string>();
            if (!seen.insert(uuid).second || item["published_release_id"].is_null()) continue;
            PluginDescriptor descriptor;
            descriptor.plugin_key = uuid;
            descriptor.name = sanitize_plugin_name(item.at("name").get<std::string>());
            descriptor.description = item.value("description", "");
            descriptor.author = item.at("creator").value("username", "");
            descriptor.version = item.at("version").get<std::string>();
            descriptor.latest_version = descriptor.version;
            descriptor.cloud = CloudPluginState{};
            descriptor.cloud->uuid = uuid;
            descriptor.cloud->is_mine = item.value("is_owner", false);
            descriptor.sharing_token = uuid;
            if (item.contains("plugin_type") && item["plugin_type"].is_string())
                descriptor.display_types.push_back(item["plugin_type"].get<std::string>());
            descriptors.push_back(std::move(descriptor));
        }
        return true;
    } catch (...) { descriptors.clear(); return false; }
}

bool CloudPluginService::request_cloud_subscribe(const std::string& uuid, std::string& error) const
{
    error.clear();
    try {
        auto& client = Errant3D::Client::instance();
        auto session = client.session(client.identity());
        session.request("PUT", item_path(uuid) + "/subscription",
                        Errant3D::Community::subscription_payload().dump());
        return true;
    } catch (const std::exception& e) { error = e.what(); return false; }
}

bool CloudPluginService::request_cloud_unsubscribe(const PluginDescriptor& plugin, std::string& error) const
{
    error.clear();
    try {
        if (!plugin.is_cloud_plugin()) throw std::runtime_error("Not a community plugin");
        auto& client = Errant3D::Client::instance();
        const auto identity = client.identity();
        auto session = client.session(identity);
        auto receipts = load_receipts(identity);
        receipts["receipts"].erase(plugin.cloud_uuid());
        save_receipts(identity, receipts);
        session.request("DELETE", item_path(plugin.cloud_uuid()) + "/subscription");
        return true;
    } catch (const std::exception& e) { error = e.what(); return false; }
}

bool CloudPluginService::download_cloud_plugin(PluginDescriptor& entry, const std::string& version,
                                              CloudPluginDownload& download, std::string& error) const
{
    download = {}; error.clear();
    try {
        if (!entry.is_cloud_plugin()) throw std::runtime_error("Not a cloud plugin");
        auto& client = Errant3D::Client::instance();
        const auto identity = client.identity();
        download.identity = identity;
        download.account_namespace = "errant3d-" + Errant3D::namespace_key(identity.origin, identity.account);
        download.session = std::make_shared<Errant3D::Client::Session>(client.session(identity));
        auto& session = *download.session;
        const auto item = session.request("GET", item_path(entry.cloud_uuid())).json();
        if (item.at("id") != entry.cloud_uuid() || item.at("kind") != "plugin")
            throw std::runtime_error("Community plugin identity mismatch");
        const auto published = release(session, item, version);
        const json* selected = &Errant3D::Community::select_package(published.at("files"), platform());
        const auto size = selected->at("size").get<uint64_t>();
        if (size == 0 || size > 100 * 1024 * 1024) throw std::runtime_error("Community package exceeds size limit");
        const auto body = session.download_community_file(entry.cloud_uuid(), selected->at("id").get<std::string>()).body;
        Errant3D::Community::verify_package(*selected, body);
        const auto extension = boost::filesystem::path(selected->at("name").get<std::string>()).extension().string();
        const bool wheel = body.size() >= 4 && body.compare(0, 4, "PK\x03\x04", 4) == 0;
        if ((extension != ".whl" && extension != ".py") || (extension == ".whl" && !wheel) ||
            (extension == ".py" && wheel) || (item.value("plugin_type", "") == "resource-texture" && !wheel))
            throw std::runtime_error("Community package format mismatch");
        const auto directory = boost::filesystem::path(data_dir()) / "errant3d" / "community-downloads" / download.account_namespace;
        boost::filesystem::create_directories(directory);
        download.package_path = directory / (Errant3D::random_uuid() + extension);
        boost::nowide::ofstream output(download.package_path.string(), std::ios::binary | std::ios::trunc);
        output.write(body.data(), static_cast<std::streamsize>(body.size()));
        output.close();
        if (!output) throw std::runtime_error("Cannot save community package");
        download.item_id = entry.cloud_uuid();
        download.release_id = published.at("id").get<std::string>();
        download.version = published.at("version").get<std::string>();
        entry.version = published.at("version").get<std::string>();
        return true;
    } catch (const std::exception& e) {
        error = e.what();
        if (!download.package_path.empty()) {
            boost::system::error_code ec;
            boost::filesystem::remove(download.package_path, ec);
        }

        download = {};
        return false;
    }
}

bool CloudPluginService::acknowledge_install(CloudPluginDownload& download, std::string& error) const
{
    bool queued = false;
    try {
        auto receipts = load_receipts(download.identity);
        Errant3D::Community::queue_receipt(receipts, download.identity, download.item_id, download.release_id, download.version);
        save_receipts(download.identity, receipts);
        queued = true;
        download.session->request("PUT", item_path(download.item_id) + "/subscription",
            Errant3D::Community::subscription_payload(download.release_id).dump());
        Errant3D::Community::acknowledge_receipt(receipts, download.item_id, download.release_id);
        save_receipts(download.identity, receipts);
        return true;
    } catch (const std::exception& e) {
        error = std::string(queued ? "Plugin installed locally; its Errant3D installation receipt will be retried: " :
                                    "Plugin installed locally; its Errant3D installation receipt could not be persisted: ") + e.what();
        return false;
    }
}

void CloudPluginService::retry_install_receipts(const std::vector<PluginDescriptor>& installed) const
{
    auto& client = Errant3D::Client::instance();
    const auto identity = client.identity();
    auto session = client.session(identity);
    auto receipts = load_receipts(identity);
    const auto scope = "errant3d-" + Errant3D::namespace_key(identity.origin, identity.account);
    const auto pending = receipts.at("receipts");
    for (const auto& [uuid, receipt] : pending.items()) {
        const auto plugin = std::find_if(installed.begin(), installed.end(), [&](const PluginDescriptor& descriptor) {
            return descriptor.cloud_uuid() == uuid && descriptor.installed_version == receipt.at("version") &&
                   !descriptor.entry_path.empty() && boost::filesystem::is_regular_file(descriptor.entry_path) &&
                   boost::filesystem::path(descriptor.plugin_root).parent_path().filename().string() == scope;
        });
        if (plugin == installed.end()) continue;
        const auto release_id = receipt.at("release_id").get<std::string>();
        if (!is_uuid(release_id)) throw std::runtime_error("Invalid pending community release identity");
        session.request("PUT", item_path(uuid) + "/subscription",
            Errant3D::Community::subscription_payload(release_id).dump());
        Errant3D::Community::acknowledge_receipt(receipts, uuid, release_id);
        save_receipts(identity, receipts);
    }
}

bool CloudPluginService::fetch_plugin_changelog(const PluginDescriptor& descriptor, std::vector<PluginChangelog>& changelog,
                                               std::string& error) const
{
    std::unordered_map<std::string, std::vector<PluginChangelog>> all;
    if (!fetch_plugin_changelog(std::vector<PluginDescriptor>{descriptor}, all, error)) return false;
    changelog = std::move(all[descriptor.cloud_uuid()]);
    return true;
}

bool CloudPluginService::fetch_plugin_changelog(const std::vector<PluginDescriptor>& descriptors,
                                               std::unordered_map<std::string, std::vector<PluginChangelog>>& changelog,
                                               std::string& error) const
{
    changelog.clear(); error.clear();
    try {
        auto& client = Errant3D::Client::instance();
        auto session = client.session(client.identity());
        for (const auto& descriptor : descriptors) {
            const auto uuid = descriptor.cloud_uuid();
            if (uuid.empty()) continue;
            const auto detail = session.request("GET", item_path(uuid)).json();
            auto& history = changelog[uuid];
            for (const auto& entry : detail.at("releases")) {
                if (!entry.contains("published_at") || entry["published_at"].is_null()) continue;
                PluginChangelog change;
                change.changelog_id = entry.at("id").get<std::string>();
                change.plugin_uuid = uuid;
                change.version = entry.at("version").get<std::string>();
                change.changelog = entry.value("changelog", "");
                wxDateTime published_at;
                const auto timestamp = entry["published_at"].get<std::string>();
                if (published_at.ParseISOCombined(wxString::FromUTF8(timestamp.substr(0, 19))))
                    change.created_time = published_at.MakeFromTimezone(wxDateTime::UTC).GetTicks();
                history.push_back(std::move(change));
            }
            sort_plugin_changelog(history);
        }
        return true;
    } catch (const std::exception& e) { error = e.what(); changelog.clear(); return false; }
}
}

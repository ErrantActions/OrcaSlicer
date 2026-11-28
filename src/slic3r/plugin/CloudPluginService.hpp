#pragma once


#include <boost/filesystem/path.hpp>

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>
#include "slic3r/Utils/Errant3DClient.hpp"

namespace Slic3r { struct PluginChangelog; }
namespace Slic3r { struct PluginDescriptor; }
namespace Slic3r { struct BundleMetadata; }
namespace Slic3r { class PresetBundle; }
namespace Slic3r { class AppConfig; }

namespace Slic3r {

class OrcaCloudServiceAgent;

struct CloudPluginDownload
{
    boost::filesystem::path package_path;
    std::string account_namespace;
    std::string item_id;
    std::string release_id;
    std::string version;
    Errant3D::AccountIdentity identity;
    std::shared_ptr<Errant3D::Client::Session> session;
};

namespace Errant3D::Community {
std::string account_namespace();
std::vector<nlohmann::json> items(Client::Session& session, const std::string& kind, const std::string& view);
int subscribed_bundles(std::vector<std::pair<std::string, std::string>>& bundles);
int shared_bundle(const std::string& id, std::map<std::string, std::map<std::string, std::string>>& presets,
                  BundleMetadata& metadata, std::string* release_id = nullptr);
bool unsubscribe(const std::string& id);
bool bundle_installed(const PresetBundle& bundle, const std::string& id,
                      const std::map<std::string, std::map<std::string, std::string>>& profiles);
bool acknowledge_bundle(Client::Session& session, const AccountIdentity& identity, const std::string& id,
                        const std::string& release, const std::string& version);
void retry_bundle_receipts(PresetBundle& bundle, const AppConfig& config);
}

class CloudPluginService
{
public:
    void set_cloud_agent(std::shared_ptr<OrcaCloudServiceAgent> agent);
    std::shared_ptr<OrcaCloudServiceAgent> get_cloud_agent() const;
    bool can_fetch_cloud_plugins() const;
    bool fetch_manifests_into_descriptors(std::vector<PluginDescriptor>& descriptors,
                                      std::vector<std::string>& not_found,
                                      std::vector<std::string>& unauthorized) const;
    bool request_cloud_subscribe(const std::string& plugin_uuid, std::string& error) const;
    bool request_cloud_unsubscribe(const PluginDescriptor& plugin, std::string& error) const;
    bool download_cloud_plugin(PluginDescriptor& entry,
                               const std::string& requested_version,
                               CloudPluginDownload& download,
                               std::string& error) const;
    bool fetch_plugin_changelog(const PluginDescriptor& descriptor, std::vector<PluginChangelog>& changelog, std::string& error) const;
    bool acknowledge_install(CloudPluginDownload& download, std::string& error) const;
    void retry_install_receipts(const std::vector<PluginDescriptor>& installed) const;
    bool fetch_plugin_changelog(const std::vector<PluginDescriptor>& descriptors,
                                std::unordered_map<std::string, std::vector<PluginChangelog>>& changelog,
                                std::string& error) const;

private:
    std::shared_ptr<OrcaCloudServiceAgent> m_orca_agent = nullptr;
};

} // namespace Slic3r

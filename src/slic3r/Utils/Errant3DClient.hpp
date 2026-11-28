#pragma once

#include "Http.hpp"
#include "Errant3DCore.hpp"
#include <atomic>
#include <mutex>
#include <string>
#include <nlohmann/json.hpp>

namespace Slic3r::Errant3D {

struct Response {
    unsigned status = 0;
    std::string body;
    nlohmann::json json() const;
};

class Client {
public:
    class Session {
    public:
        Response request(const std::string& method, const std::string& path, const std::string& body = "");
        Response upload(const boost::filesystem::path& file, const std::string& filename, Http::ProgressFn progress);
        Response download_community_file(const std::string& item, const std::string& file);
    private:
        friend class Client;
        Session(Client& client, const AccountIdentity& expected);
        Client& m_client;
        AccountLease m_lease;
    };
    static Client& instance();
    void configure(const std::string& origin, const std::string& account, bool allow_localhost);
    std::string origin() const;
    std::string account() const;
    AccountIdentity identity() const;
    Session session(const AccountIdentity& expected);
    bool linked() const;
    void unlink();
    void accept_tokens(const std::string& origin, const nlohmann::json& tokens, bool allow_localhost);
    Response request(const std::string& method, const std::string& path, const std::string& body = "");
    Response upload(const boost::filesystem::path& file, const std::string& filename,
                    Http::ProgressFn progress);
    static Response public_request(const std::string& origin, const std::string& path,
                                   const nlohmann::json& payload, bool allow_localhost);
private:
    Response request_locked(const std::string& method, const std::string& path, const std::string& body);
    Response upload_locked(const boost::filesystem::path& file, const std::string& filename, Http::ProgressFn progress);
    Response download_community_file_locked(const std::string& item, const std::string& file);
    void store_tokens(const nlohmann::json& tokens);
    void refresh();
    mutable std::mutex m_mutex;
    AccountIdentity m_identity;
    nlohmann::json m_tokens;
    std::atomic_bool m_linked{false};
};

// Reads raw_config without passing its opaque member values through a JSON serializer.
std::string snapshot_raw(const std::string& response);

} // namespace Slic3r::Errant3D

#include "Errant3DClient.hpp"
#include "Errant3DCore.hpp"
#include "Errant3DCommunity.hpp"

#include <ctime>
#include <algorithm>
#include <stdexcept>
#include <utility>
#include <wx/secretstore.h>
#include <wx/string.h>

namespace Slic3r::Errant3D {
namespace {
wxString vault_service(const std::string& origin, const std::string& account)
{
    return wxString::FromUTF8("Errant3D|" + origin + "|" + account);
}

Response perform(Http& http)
{
    Response response;
    http.on_complete([&](std::string body, unsigned status) {
            response.status = status;
            response.body = std::move(body);
        })
        .on_error([&](std::string, std::string, unsigned status) { response.status = status; })
        .perform_sync();
    return response;
}

void prepare(Http& http)
{
    http.isolated_account_transport().timeout_connect(10).timeout_max(30).size_limit(16 * 1024 * 1024);
    http.header("Accept", "application/json");
}

Response send(const std::string& origin, const std::string& method, const std::string& path,
              const std::string& body, const std::string& token = "")
{
    if (path.empty() || path.front() != '/' || path.find("..") != std::string::npos ||
        path.find_first_of("\r\n#") != std::string::npos)
        throw std::runtime_error("Invalid Errant3D API path");
    auto http = method == "GET" ? Http::get(origin + path) :
                method == "DELETE" ? Http::del(origin + path) :
                method == "PUT" ? Http::put2(origin + path) : Http::post(origin + path);
    prepare(http);
    if (path.rfind("/api/community/items/", 0) == 0 && path.find("/releases/") != std::string::npos)
        http.timeout_max(300).size_limit(100 * 1024 * 1024);
    if (!token.empty()) http.header("Authorization", "Bearer " + token);
    if (method != "GET") {
        http.header("Content-Type", "application/json");
        if (method == "DELETE") http.set_del_body(body);
        else http.set_post_body(body);
    }
    return perform(http);
}

void require_success(const Response& response)
{
    if (response.status < 200 || response.status >= 300)
        throw std::runtime_error("Errant3D request failed");
}
}

nlohmann::json Response::json() const
{
    require_success(*this);
    return nlohmann::json::parse(body);
}

Client& Client::instance()
{
    static Client client;
    return client;
}

void Client::configure(const std::string& origin, const std::string& account, bool allow_localhost)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_identity = {canonical_origin(origin, allow_localhost), account};
    m_tokens = nullptr;
    m_linked.store(false);
    if (account.empty()) return;
    auto store = wxSecretStore::GetDefault();
    wxString user;
    wxSecretValue secret;
    if (store.IsOk() && store.Load(vault_service(m_identity.origin, m_identity.account), user, secret)) {
        auto tokens = nlohmann::json::parse(std::string(static_cast<const char*>(secret.GetData()), secret.GetSize()));
        if (tokens.at("account_id") == account) {
            m_tokens = std::move(tokens);
            m_linked.store(true);
        }
    }
}

std::string Client::origin() const { return identity().origin; }
std::string Client::account() const { return identity().account; }
AccountIdentity Client::identity() const { std::lock_guard<std::mutex> lock(m_mutex); return m_identity; }
Client::Session Client::session(const AccountIdentity& expected) { return Session(*this, expected); }
bool Client::linked() const { return m_linked.load(); }

Client::Session::Session(Client& client, const AccountIdentity& expected) :
    m_client(client), m_lease(client.m_mutex, expected, client.m_identity)
{
    if (!client.m_tokens.is_object()) throw std::runtime_error("Errant3D is not linked");
}

Response Client::Session::request(const std::string& method, const std::string& path, const std::string& body)
{
    return m_client.request_locked(method, path, body);
}

Response Client::Session::upload(const boost::filesystem::path& file, const std::string& filename, Http::ProgressFn progress)
{
    return m_client.upload_locked(file, filename, std::move(progress));
}

Response Client::Session::download_community_file(const std::string& item, const std::string& file)
{
    return m_client.download_community_file_locked(item, file);
}

Response Client::download_community_file_locked(const std::string& item, const std::string& file)
{
    const auto path = Community::file_path(item, file);
    if (!m_tokens.is_object()) throw std::runtime_error("Errant3D is not linked");
    if (m_tokens.value("expires_at_epoch", 0LL) <= std::time(nullptr) + 60) refresh();
    const auto download = [&] {
        auto http = Http::get(m_identity.origin + path);
        prepare(http);
        http.timeout_max(300).size_limit(100 * 1024 * 1024)
            .header("Accept", "application/octet-stream")
            .header("Authorization", "Bearer " + m_tokens.at("access_token").get<std::string>());
        return perform(http);
    };
    auto response = download();
    if (response.status == 401) {
        refresh();
        response = download();
    }
    require_success(response);
    return response;
}

void Client::unlink()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    auto store = wxSecretStore::GetDefault();
    if (m_tokens.is_object() && (!store.IsOk() || !store.Delete(vault_service(m_identity.origin, m_identity.account))))
        throw std::runtime_error("Cannot remove Errant3D credentials from the system store");
    m_tokens = nullptr;
    m_linked.store(false);
}

void Client::store_tokens(const nlohmann::json& response)
{
    if (response.at("account_id").get<std::string>() != m_identity.account ||
        response.at("access_token").get<std::string>().empty() ||
        response.at("refresh_token").get<std::string>().empty())
        throw std::runtime_error("Errant3D account mismatch");
    const auto access = response.at("access_token").get<std::string>();
    if (access.size() > 65536 || std::any_of(access.begin(), access.end(),
        [](unsigned char ch) { return ch <= 32 || ch >= 127; }))
        throw std::runtime_error("Invalid Errant3D access token");
    auto tokens = response;
    tokens["expires_at_epoch"] = std::time(nullptr) + response.at("expires_in").get<long long>();
    auto store = wxSecretStore::GetDefault();
    if (!store.IsOk() || !store.Save(vault_service(m_identity.origin, m_identity.account),
                                    wxString::FromUTF8(m_identity.account),
                                    wxSecretValue(wxString::FromUTF8(tokens.dump()))))
        throw std::runtime_error("Errant3D requires the operating system credential store");
    m_tokens = std::move(tokens);
    m_linked.store(true);
}

void Client::accept_tokens(const std::string& origin, const nlohmann::json& tokens, bool allow_localhost)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_tokens = nullptr;
    m_linked.store(false);
    m_identity = {canonical_origin(origin, allow_localhost), tokens.at("account_id").get<std::string>()};
    if (m_identity.account.empty()) throw std::runtime_error("Missing Errant3D account");
    store_tokens(tokens);
}

void Client::refresh()
{
    if (!m_tokens.is_object()) throw std::runtime_error("Errant3D is not linked");
    const auto response = send(m_identity.origin, "POST", "/api/desktop-sessions/refresh",
                               nlohmann::json({{"refresh_token", m_tokens.at("refresh_token")}}).dump());
    store_tokens(response.json());
}

Response Client::request(const std::string& method, const std::string& path, const std::string& body)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return request_locked(method, path, body);
}

Response Client::request_locked(const std::string& method, const std::string& path, const std::string& body)
{
    if (!m_tokens.is_object()) throw std::runtime_error("Errant3D is not linked");
    if (m_tokens.value("expires_at_epoch", 0LL) <= std::time(nullptr) + 60) refresh();
    auto response = send(m_identity.origin, method, path, body, m_tokens.at("access_token").get<std::string>());
    if (response.status == 401) {
        refresh();
        response = send(m_identity.origin, method, path, body, m_tokens.at("access_token").get<std::string>());
    }
    require_success(response);
    return response;
}

Response Client::upload(const boost::filesystem::path& file, const std::string& filename, Http::ProgressFn progress)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return upload_locked(file, filename, std::move(progress));
}

Response Client::upload_locked(const boost::filesystem::path& file, const std::string& filename, Http::ProgressFn progress)
{
    if (!m_tokens.is_object()) throw std::runtime_error("Errant3D is not linked");
    if (m_tokens.value("expires_at_epoch", 0LL) <= std::time(nullptr) + 60) refresh();
    auto http = Http::post(m_identity.origin + "/api/files");
    prepare(http);
    http.timeout_max(600).header("Authorization", "Bearer " + m_tokens.at("access_token").get<std::string>())
        .form_add_file("file", file, filename).on_progress(std::move(progress));
    auto response = perform(http);
    require_success(response);
    return response;
}

Response Client::public_request(const std::string& origin, const std::string& path,
                                const nlohmann::json& payload, bool allow_localhost)
{
    auto response = send(canonical_origin(origin, allow_localhost), "POST", path, payload.dump());
    require_success(response);
    return response;
}

std::string snapshot_raw(const std::string& response)
{
    const auto members = raw_members(response);
    const auto& raw = members.at("raw_config");
    if (!raw.empty() && raw.front() == '"') return nlohmann::json::parse(raw).get<std::string>();
    raw_members(raw);
    return raw;
}
} // namespace Slic3r::Errant3D

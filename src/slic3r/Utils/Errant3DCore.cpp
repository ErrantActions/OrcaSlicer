#include "Errant3DCore.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <regex>
#include <stdexcept>
#include <vector>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

namespace Slic3r::Errant3D {
AccountLease::AccountLease(std::mutex& mutex, const AccountIdentity& expected, const AccountIdentity& current) :
    m_lock(mutex)
{
    if (expected.origin.empty() || expected.account.empty() || !(expected == current))
        throw std::runtime_error("Errant3D queued account no longer matches the linked account");
}

bool valid_filament_identity(const RawMembers& fields)
{
    return valid_preset_identity(fields, "filament");
}

bool valid_preset_identity(const RawMembers& fields, const std::string& type)
{
    if (!fields.count("version")) return false;
    if (fields.count("type") && nlohmann::json::parse(fields.at("type")) != type) return false;
    const std::map<std::string, std::string> identities = {
        {"filament", "filament_settings_id"}, {"printer", "printer_settings_id"}, {"process", "print_settings_id"}
    };
    if (!identities.count(type)) return false;
    for (const auto& identity : identities)
        if ((fields.count(identity.second) != 0) != (identity.first == type)) return false;
    return true;
}

namespace {
void whitespace(const std::string& s, size_t& pos)
{
    while (pos < s.size() && std::isspace(static_cast<unsigned char>(s[pos]))) ++pos;
}

size_t string_end(const std::string& s, size_t pos)
{
    for (++pos; pos < s.size(); ++pos) {
        if (s[pos] == '\\') ++pos;
        else if (s[pos] == '"') return pos + 1;
    }
    throw std::runtime_error("Invalid JSON string");
}

std::string base64url(const unsigned char* data, size_t size)
{
    std::string result(4 * ((size + 2) / 3), '\0');
    EVP_EncodeBlock(reinterpret_cast<unsigned char*>(result.data()), data, static_cast<int>(size));
    while (!result.empty() && result.back() == '=') result.pop_back();
    std::replace(result.begin(), result.end(), '+', '-');
    std::replace(result.begin(), result.end(), '/', '_');
    return result;
}
}

RawMembers raw_members(const std::string& object)
{
    const auto parsed = nlohmann::json::parse(object);
    if (!parsed.is_object()) throw std::runtime_error("Expected a JSON object");
    RawMembers result;
    size_t pos = object.find('{') + 1;
    whitespace(object, pos);
    while (pos < object.size() && object[pos] != '}') {
        const size_t key_start = pos;
        pos = string_end(object, pos);
        const auto key = nlohmann::json::parse(object.substr(key_start, pos - key_start)).get<std::string>();
        whitespace(object, pos);
        ++pos; // colon; syntax was validated above
        whitespace(object, pos);
        const size_t start = pos;
        int depth = 0;
        for (; pos < object.size(); ++pos) {
            const char ch = object[pos];
            if (ch == '"') { pos = string_end(object, pos) - 1; continue; }
            if ((ch == ',' || ch == '}') && depth == 0) break;
            if (ch == '[' || ch == '{') ++depth;
            if (ch == ']' || ch == '}') --depth;
        }
        size_t end = pos;
        while (end > start && std::isspace(static_cast<unsigned char>(object[end - 1]))) --end;
        if (!result.emplace(key, object.substr(start, end - start)).second)
            throw std::runtime_error("Duplicate JSON member");
        if (object[pos] == ',') { ++pos; whitespace(object, pos); }
    }
    return result;
}

std::string raw_object(const RawMembers& members)
{
    std::string out = "{";
    for (const auto& member : members) {
        if (out.size() > 1) out += ',';
        out += nlohmann::json(member.first).dump() + ":" + member.second;
    }
    return out + "}";
}

std::vector<std::string> raw_array(const std::string& array)
{
    const auto parsed = nlohmann::json::parse(array);
    if (!parsed.is_array()) throw std::runtime_error("Expected a JSON array");
    std::vector<std::string> result;
    size_t pos = array.find('[') + 1;
    whitespace(array, pos);
    while (pos < array.size() && array[pos] != ']') {
        const size_t start = pos;
        int depth = 0;
        for (; pos < array.size(); ++pos) {
            const char ch = array[pos];
            if (ch == '"') { pos = string_end(array, pos) - 1; continue; }
            if ((ch == ',' || ch == ']') && depth == 0) break;
            if (ch == '[' || ch == '{') ++depth;
            if (ch == ']' || ch == '}') --depth;
        }
        result.push_back(array.substr(start, pos - start));
        if (array[pos] == ',') { ++pos; whitespace(array, pos); }
    }
    return result;
}

std::string overlay(const std::string& shadow, const std::string& baseline, const std::string& saved)
{
    auto result = raw_members(shadow);
    const auto before = raw_members(baseline);
    const auto after = raw_members(saved);
    for (const auto& item : before)
        if (after.count(item.first) == 0) result.erase(item.first);
    for (const auto& item : after) {
        const auto previous = before.find(item.first);
        if (previous == before.end() ||
            nlohmann::json::parse(previous->second) != nlohmann::json::parse(item.second))
            result[item.first] = item.second;
    }
    return raw_object(result);
}

std::string canonical_origin(const std::string& value, bool allow_localhost)
{
    static const std::regex syntax(R"(^(https?)://(\[::1\]|[A-Za-z0-9](?:[A-Za-z0-9.-]*[A-Za-z0-9])?)(?::([0-9]{1,5}))?/?$)");
    std::smatch match;
    if (!std::regex_match(value, match, syntax)) throw std::runtime_error("Invalid Errant3D origin");
    std::string host = match[2].str();
    std::transform(host.begin(), host.end(), host.begin(), [](unsigned char ch) { return std::tolower(ch); });
    const bool local = host == "localhost" || host == "127.0.0.1" || host == "[::1]";
    if (match[1] != "https" && !(allow_localhost && local))
        throw std::runtime_error("Errant3D requires HTTPS");
    std::string port = match[3].str();
    if (!port.empty()) {
        const auto number = std::stoul(port);
        if (number == 0 || number > 65535) throw std::runtime_error("Invalid Errant3D port");
        port = std::to_string(number);
        if ((match[1] == "https" && port == "443") || (match[1] == "http" && port == "80")) port.clear();
    }
    return match[1].str() + "://" + host + (port.empty() ? "" : ":" + port);
}

std::string namespace_key(const std::string& origin, const std::string& account)
{
    const std::string input = origin + '\0' + account;
    std::array<unsigned char, SHA256_DIGEST_LENGTH> digest{};
    SHA256(reinterpret_cast<const unsigned char*>(input.data()), input.size(), digest.data());
    static const char hex[] = "0123456789abcdef";
    std::string result;
    for (const auto byte : digest) { result += hex[byte >> 4]; result += hex[byte & 15]; }
    return result;
}

std::string pkce_verifier()
{
    std::array<unsigned char, 32> bytes{};
    if (RAND_bytes(bytes.data(), static_cast<int>(bytes.size())) != 1)
        throw std::runtime_error("Secure random generator unavailable");
    return base64url(bytes.data(), bytes.size());
}

std::string pkce_challenge(const std::string& verifier)
{
    std::array<unsigned char, SHA256_DIGEST_LENGTH> bytes{};
    SHA256(reinterpret_cast<const unsigned char*>(verifier.data()), verifier.size(), bytes.data());
    return base64url(bytes.data(), bytes.size());
}

std::string random_uuid()
{
    std::array<unsigned char, 16> bytes{};
    if (RAND_bytes(bytes.data(), static_cast<int>(bytes.size())) != 1)
        throw std::runtime_error("Secure random generator unavailable");
    bytes[6] = (bytes[6] & 15) | 64;
    bytes[8] = (bytes[8] & 63) | 128;
    static const char hex[] = "0123456789abcdef";
    std::string result;
    for (size_t i = 0; i < bytes.size(); ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10) result += '-';
        result += hex[bytes[i] >> 4]; result += hex[bytes[i] & 15];
    }
    return result;
}

bool syncable_filament(bool filament, bool user, bool external, bool bundled, bool embedded)
{
    return filament && user && !external && !bundled && !embedded;
}

void enqueue_operation(nlohmann::json& manifest, const std::string& id, const std::string& name,
                       const std::string& raw, bool deleted)
{
    auto& entry = manifest["entries"][id];
    auto& outbox = manifest["outbox"];
    if (!outbox.is_array()) outbox = nlohmann::json::array();
    outbox.push_back({{"id", id}, {"name", name}, {"raw", raw}, {"deleted", deleted},
                     {"type", entry.value("type", "filament")},
                     {"base_revision", entry.value("revision", 0)}, {"operation_id", random_uuid()},
                     {"create", entry.value("revision", 0) == 0 && !entry.value("has_operation", false) && !deleted}});
    entry["has_operation"] = true;
}

bool acknowledge_operation(nlohmann::json& manifest, const std::string& operation_id)
{
    auto& outbox = manifest["outbox"];
    for (auto it = outbox.begin(); it != outbox.end(); ++it)
        if (it->at("operation_id") == operation_id) { outbox.erase(it); return true; }
    return false;
}

bool incoming_blocked(bool active, bool dirty, bool pending_local_operation)
{
    return (active && dirty) || pending_local_operation;
}
} // namespace Slic3r::Errant3D

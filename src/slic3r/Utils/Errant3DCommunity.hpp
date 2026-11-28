#pragma once

#include "Errant3DCore.hpp"
#include "libslic3r/Semver.hpp"
#include "libslic3r_version.h"
#include <openssl/sha.h>
#include <array>
#include <cctype>
#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace Slic3r::Errant3D::Community {
inline bool slicer_compatible(const std::string& minimum)
{
    const auto required = Semver::parse(minimum);
    const auto engine = Semver::parse(SoftFever_VERSION);
    return required && engine && !(*engine < *required);
}

inline bool valid_id(const std::string& id)
{
    if (id.size() != 36) return false;
    for (size_t i = 0; i < id.size(); ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (id[i] != '-') return false;
        } else if (!std::isxdigit(static_cast<unsigned char>(id[i]))) return false;
    }
    return true;
}

inline nlohmann::json subscription_payload(const std::string& installed_release = "")
{
    if (installed_release.empty()) return nlohmann::json::object();
    if (!valid_id(installed_release)) throw std::runtime_error("Invalid community installed release identity");
    return {{"installed_release_id", installed_release}};
}

inline std::string file_path(const std::string& item, const std::string& file)
{
    if (!valid_id(item) || !valid_id(file)) throw std::runtime_error("Invalid community file identity");
    return "/api/community/items/" + item + "/files/" + file;
}

inline std::string sha256(const std::string& bytes)
{
    std::array<unsigned char, SHA256_DIGEST_LENGTH> hash{};
    SHA256(reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size(), hash.data());
    std::ostringstream out;
    for (const auto byte : hash) out << std::hex << std::setw(2) << std::setfill('0') << static_cast<int>(byte);
    return out.str();
}

inline bool compatible_target(const std::string& target, const std::string& platform)
{
    const auto generic = platform.substr(0, platform.find('_'));
    return target == "any" || target == platform || target == generic ||
           (generic == "macosx" && target == "macosx_universal");
}

inline const nlohmann::json& select_package(const nlohmann::json& files, const std::string& platform)
{
    const nlohmann::json* selected = nullptr;
    int rank = -1;
    bool ambiguous = false;
    for (const auto& file : files) {
        const auto role = file.at("role").get<std::string>();
        const auto target = file.at("target").get<std::string>();
        if ((role != "plugin" && role != "generated") || !compatible_target(target, platform)) continue;
        const int candidate = target == platform ? 3 : target == "any" ? 0 : 1;
        if (candidate == rank) ambiguous = true;
        if (candidate > rank) { selected = &file; rank = candidate; ambiguous = false; }
    }
    if (!selected) throw std::runtime_error("No plugin package for this platform");
    if (ambiguous) throw std::runtime_error("Ambiguous community plugin package");
    return *selected;
}

inline void verify_package(const nlohmann::json& file, const std::string& body)
{
    const auto size = file.at("size").get<uint64_t>();
    if (size == 0 || size > 100 * 1024 * 1024 || body.size() != size ||
        sha256(body) != file.at("sha256").get<std::string>())
        throw std::runtime_error("Community package digest or size mismatch");
}

inline std::map<std::string, std::string> profile_values(const std::string& raw, const std::string& type)
{
    const auto fields = raw_members(raw);
    if (!valid_preset_identity(fields, type)) throw std::runtime_error("Invalid bundle profile");
    std::map<std::string, std::string> result;
    for (const auto& [key, value] : fields)
        result[key] = !value.empty() && value.front() == '"' ? nlohmann::json::parse(value).get<std::string>() : value;
    result["type"] = type == "process" ? "print" : type;
    return result;
}

inline void queue_receipt(nlohmann::json& state, const AccountIdentity& identity, const std::string& item,
                          const std::string& release, const std::string& version)
{
    if (state.at("origin") != identity.origin || state.at("account") != identity.account ||
        !valid_id(item) || !valid_id(release) || version.empty())
        throw std::runtime_error("Invalid community installation receipt identity");
    state["receipts"][item] = {{"release_id", release}, {"version", version}};
}

inline bool acknowledge_receipt(nlohmann::json& state, const std::string& item, const std::string& release)
{
    auto& receipts = state.at("receipts");
    if (!receipts.contains(item) || receipts.at(item).at("release_id") != release) return false;
    receipts.erase(item);
    return true;
}
}

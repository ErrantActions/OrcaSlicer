#pragma once

#include <map>
#include <mutex>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>

namespace Slic3r::Errant3D {

// Values are verbatim JSON slices, not parsed/re-encoded numbers or opaque objects.
using RawMembers = std::map<std::string, std::string>;
struct AccountIdentity {
    std::string origin;
    std::string account;
    bool operator==(const AccountIdentity& other) const { return origin == other.origin && account == other.account; }
};

// Holds the credential-state mutex for an entire multi-request account operation.
class AccountLease {
public:
    AccountLease(std::mutex& mutex, const AccountIdentity& expected, const AccountIdentity& current);
private:
    std::unique_lock<std::mutex> m_lock;
};

bool valid_filament_identity(const RawMembers& fields);
bool valid_preset_identity(const RawMembers& fields, const std::string& type);
RawMembers raw_members(const std::string& object);
std::vector<std::string> raw_array(const std::string& array);
std::string raw_object(const RawMembers& members);
std::string overlay(const std::string& shadow, const std::string& baseline, const std::string& saved);
std::string canonical_origin(const std::string& value, bool allow_localhost = false);
std::string namespace_key(const std::string& origin, const std::string& account);
std::string random_uuid();
std::string pkce_verifier();
std::string pkce_challenge(const std::string& verifier);
bool syncable_filament(bool filament, bool user, bool external, bool bundled, bool embedded);

// The journal lives outside managed preset directories. Never infer deletions from missing files.
void enqueue_operation(nlohmann::json& manifest, const std::string& id, const std::string& name,
                       const std::string& raw, bool deleted);
bool acknowledge_operation(nlohmann::json& manifest, const std::string& operation_id);
bool incoming_blocked(bool active, bool dirty, bool pending_local_operation);

} // namespace Slic3r::Errant3D

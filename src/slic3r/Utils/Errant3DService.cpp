#include "Errant3DService.hpp"
#include "Errant3DClient.hpp"
#include "Errant3DCore.hpp"
#include "slic3r/plugin/PluginManager.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/LifecycleEvents.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/Utils.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/I18N.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <ctime>
#include <fstream>
#include <future>
#include <iterator>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include <boost/filesystem.hpp>
#include <boost/nowide/fstream.hpp>
#include <wx/button.h>
#include <wx/checkbox.h>
#include <wx/dialog.h>
#include <wx/datetime.h>
#include <wx/msgdlg.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/textctrl.h>
#include <wx/thread.h>
#include <wx/timer.h>
#include <wx/utils.h>

namespace Slic3r::Errant3D {
namespace {
using nlohmann::json;
std::atomic_bool private_filament_sync{false};

std::string read_file(const std::string& path)
{
    boost::nowide::ifstream stream(path, std::ios::binary);
    if (!stream) throw std::runtime_error("Cannot read Errant3D state or preset");
    return std::string(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
}

void persist(const std::string& path, const json& value)
{
    if (write_file_atomically(path, value.dump(), true))
        throw std::runtime_error("Cannot persist Errant3D journal");
}

bool eligible(const Preset& preset)
{
    const bool supported = preset.type == Preset::TYPE_FILAMENT || preset.type == Preset::TYPE_PRINTER ||
                           preset.type == Preset::TYPE_PRINT;
    return syncable_filament(supported, preset.is_user(),
                             preset.is_external, preset.is_from_bundle(), preset.is_project_embedded);
}

std::string preset_kind(Preset::Type type)
{
    switch (type) {
    case Preset::TYPE_FILAMENT: return "filament";
    case Preset::TYPE_PRINTER: return "printer";
    case Preset::TYPE_PRINT: return "process";
    default: throw std::runtime_error("Unsupported Errant3D preset type");
    }
}

PresetCollection& collection_for(PresetBundle& bundle, const std::string& type)
{
    if (type == "filament") return bundle.filaments;
    if (type == "printer") return bundle.printers;
    if (type == "process") return bundle.prints;
    throw std::runtime_error("Unsupported Errant3D profile type");
}

bool has_operation(const json& state, const std::string& id)
{
    for (const auto& operation : state.at("outbox"))
        if (operation.at("id") == id) return true;
    return false;
}

std::string make_payload(const json& operation)
{
    RawMembers fields = raw_members(json({{"id", operation.at("id")}, {"name", operation.at("name")},
        {"type", operation.value("type", "filament")},
        {"base_revision", operation.at("base_revision")}, {"operation_id", operation.at("operation_id")}}).dump());
    if (!operation.at("deleted").get<bool>()) fields["raw_config"] = operation.at("raw").get<std::string>();
    else { fields.erase("id"); fields.erase("name"); fields.erase("type"); }
    return raw_object(fields);
}

struct Cycle {
    std::vector<std::string> snapshots;
    std::vector<std::string> acknowledged;
    std::vector<std::string> completed_requests;
    json cursor = 0;
    std::string request_id;
};

Cycle network_cycle(json state, bool completion_only = false)
{
    auto& client = Client::instance();
    Cycle result;
    result.cursor = state.at("cursor");
    for (const auto& request : state.value("complete", json::array())) {
        client.request("POST", "/api/slicer-presets/sync/complete", json({{"request_id", request}}).dump());
        result.completed_requests.push_back(request.get<std::string>());
    }
    if (completion_only) return result;
    for (const auto& operation : state.at("outbox")) {
        const std::string id = operation.at("id");
        const bool remove = operation.at("deleted");
        const bool create = operation.at("create");
        const std::string path = "/api/slicer-presets" + (create && !remove ? "" : "/" + Http::url_encode(id));
        const auto response = client.request(remove ? "DELETE" : create ? "POST" : "PUT", path, make_payload(operation));
        const auto dto = response.json();
        if (dto.value("acknowledged_operation_id", "") != operation.at("operation_id").get<std::string>())
            throw std::runtime_error("Errant3D did not acknowledge the saved operation");
        result.acknowledged.push_back(operation.at("operation_id").get<std::string>());
        result.snapshots.push_back(response.body);
    }
    result.cursor = state.at("cursor");
    json through;
    bool more = true;
    while (more) {
        const std::string after = result.cursor.is_string() ? result.cursor.get<std::string>() : result.cursor.dump();
        std::string path = "/api/slicer-presets/changes?limit=20&after=" + Http::url_encode(after);
        if (!through.is_null())
            path += "&through=" + Http::url_encode(through.is_string() ? through.get<std::string>() : through.dump());
        const auto response = client.request("GET", path);
        const auto page = response.json();
        if (through.is_null()) through = page.at("through");
        else if (through != page.at("through")) throw std::runtime_error("Errant3D sync bound changed");
        for (const auto& item : raw_array(raw_members(response.body).at("items")))
            result.snapshots.push_back(raw_members(item).at("preset"));
        const auto next = page.at("next_cursor");
        more = page.at("has_more").get<bool>();
        if (more && next == result.cursor) throw std::runtime_error("Errant3D cursor did not advance");
        result.cursor = next;
        result.request_id = page.contains("sync_request_id") && page.at("sync_request_id").is_string() ?
            page.at("sync_request_id").get<std::string>() : "";
    }
    return result;
}
}

bool import_filament_preset(PresetBundle& bundle, std::string file)
{
    return import_preset(bundle, std::move(file), "filament");
}

bool import_preset(PresetBundle& bundle, std::string file, const std::string& type)
{
    const auto fields = raw_members(read_file(file));
    if (!valid_preset_identity(fields, type)) return false;
    auto& collection = collection_for(bundle, type);
    if (collection.current_is_dirty() || bundle.prints.current_is_dirty() || bundle.printers.current_is_dirty())
        return false;
    const auto selected = collection.get_selected_preset().name;
    const auto name = json::parse(fields.at("name")).get<std::string>();
    PresetsConfigSubstitutions substitutions;
    std::vector<std::string> imported;
    int overwrite = 3;
    if (!bundle.import_json_presets(substitutions, file, [](const std::string&) { return 3; },
                                   ForwardCompatibilitySubstitutionRule::EnableSilent, overwrite, imported))
        return false;
    auto* preset = collection.find_preset(name, false);
    if (imported.empty() || !preset || !boost::filesystem::exists(preset->file)) return false;
    preset->is_external = false;
    preset->setting_id.clear();
    preset->user_id.clear();
    preset->sync_info.clear();
    const auto parent_name = preset->inherits();
    auto* parent = parent_name.empty() ? nullptr : collection.find_preset2(parent_name, true);
    if (!preset->save(parent ? &parent->config : nullptr)) return false;
    return collection.select_preset_by_name(selected, true);
}

struct Service::Impl : wxEvtHandler {
    PresetBundle& bundle;
    AppConfig& config;
    wxTimer timer;
    std::future<Cycle> work;
    std::future<json> link_work;
    std::future<void> community_work;
    std::string community_account;
    json state;
    json owners = json::object();
    std::string root;
    std::string state_path;
    std::string owner_path;
    std::string scope;
    std::string origin;
    std::string device_code;
    std::string verifier;
    std::chrono::steady_clock::time_point link_deadline;
    wxString status = _L("Errant3D is disabled.");
    bool enabled = false;
    bool local = false;
    bool applying = false;
    bool stopped = false;
    bool manual_requested = false;
    unsigned link_interval = 5;
    std::shared_ptr<std::atomic_bool> alive = std::make_shared<std::atomic_bool>(true);
    unsigned ticks = 0;
    wxString pending_status;

    Impl(PresetBundle& bundle, AppConfig& config) : bundle(bundle), config(config), timer(this)
    {
        root = (boost::filesystem::path(data_dir()) / "errant3d").string();
        boost::filesystem::create_directories(root);
        owner_path = (boost::filesystem::path(root) / "owners.json").string();
        if (boost::filesystem::exists(owner_path)) owners = json::parse(read_file(owner_path));
        if (!owners.contains("format") || owners.at("format") != 2) {
            owners = {{"format", 2}, {"types", {{"filament", owners}, {"printer", json::object()},
                                                {"process", json::object()}}}};
            save_owners();
        }
        enabled = config.get("errant3d_enabled") == "true";
        Service::initialize_privacy(config);
        if (!ownership("filament").empty() || !ownership("printer").empty() || !ownership("process").empty())
            private_filament_sync.store(true);
        local = config.get("errant3d_localhost_development") == "true";
        origin = config.get("errant3d_origin");
        if (origin.empty()) origin = "https://print.errantactions.com";
        if (!origin.empty()) {
            Client::instance().configure(origin, config.get("errant3d_account"), local);
            load_state();
        }
        Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
            tick();
            if (++community_ticks % 60 == 0) refresh_community();
        });
        set_native_lifecycle_hook_fn([this](LifecycleEvent event, const LifecycleEventContext& context) {
            if (event != LifecycleEvent::PresetSaved && event != LifecycleEvent::PresetDeleted) return;
            std::string type;
            for (const auto native_type : {Preset::TYPE_FILAMENT, Preset::TYPE_PRINTER, Preset::TYPE_PRINT})
                if (context.source == Preset::get_type_string(native_type)) type = preset_kind(native_type);
            if (type.empty()) return;
            if (!wxIsMainThread()) {
                const auto life = alive;
                GUI::wxGetApp().CallAfter([this, life, event, context, type] {
                    if (life->load()) lifecycle(event, type, context.name, context.previous_name);
                });
            } else lifecycle(event, type, context.name, context.previous_name);
        });
        timer.Start(1000);
    }

    ~Impl() override
    {
        stopped = true;
        alive->store(false);
        timer.Stop();
        set_native_lifecycle_hook_fn({});
        if (work.valid()) work.wait();
        if (link_work.valid()) link_work.wait();
        if (community_work.valid()) community_work.wait();
    }

    unsigned community_ticks = 0;
    void refresh_community()
    {
        if (stopped || !Client::instance().linked() || config.get_stealth_mode()) return;
        if (community_work.valid() && community_work.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
        community_work = std::async(std::launch::async, [] {
            try {
                PluginManager::instance().fetch_plugins_from_cloud();
                GUI::wxGetApp().check_bundle_updates();
            } catch (...) {
                BOOST_LOG_TRIVIAL(warning) << "Errant3D community refresh failed";
            }
        });
    }

    void load_state()
    {
        const auto account = Client::instance().account();
        scope = namespace_key(origin, account);
        state_path = (boost::filesystem::path(root) / (scope + ".json")).string();
        state = {{"origin", origin}, {"account", account}, {"cursor", 0}, {"entries", json::object()},
                 {"outbox", json::array()}, {"incoming", json::array()}, {"complete", json::array()}};
        if (boost::filesystem::exists(state_path)) {
            state = json::parse(read_file(state_path));
            if (state.at("origin") != origin || state.at("account") != account)
                throw std::runtime_error("Errant3D journal account mismatch");
        }
        if (state.value("protocol_version", 1) < 2) {
            // Re-read the common history once: a legacy filament cursor may have skipped other types.
            state["cursor"] = 0;
            state["protocol_version"] = 2;
            save();
        }
    }

    json& ownership(const std::string& type) { return owners.at("types").at(type); }

    void save()
    {
        try { persist(state_path, state); }
        catch (...) { enabled = false; throw; }
    }

    void save_owners()
    {
        try { persist(owner_path, owners); }
        catch (...) { enabled = false; throw; }
    }

    std::string entry_for_name(const std::string& name, const std::string& type = "filament") const
    {
        for (auto it = state.at("entries").begin(); it != state.at("entries").end(); ++it)
            if (it.value().value("name", "") == name && it.value().value("type", "filament") == type) return it.key();
        return "";
    }

    void capture(const Preset& preset, bool scan = false, const std::string& source_name = "")
    {
        if (!eligible(preset) || preset.file.empty()) return;
        const auto type = preset_kind(preset.type);
        auto& owned = ownership(type);
        if (owned.contains(preset.name) && owned.at(preset.name) != scope) return;
        for (const auto& entry : state["entries"]) {
            if (entry.value("type", "filament") != type) continue;
            for (const auto& retired : entry.value("retired_names", json::array()))
                if (retired == preset.name) return;
        }
        if (scan)
            for (const auto& pending : state["incoming"])
                if (const auto dto = json::parse(pending.get<std::string>());
                    dto.at("name") == preset.name && dto.value("type", "filament") == type) return;
        const auto raw = read_file(preset.file);
        raw_members(raw);
        std::string id = entry_for_name(preset.name, type);
        if (id.empty()) id = random_uuid();
        auto& entry = state["entries"][id];
        if (!entry.is_object()) entry = json::object();
        entry["type"] = type;
        if (!source_name.empty() && source_name != preset.name) {
            const auto source_id = entry_for_name(source_name, type);
            if (!source_id.empty()) {
                const auto& source = state["entries"][source_id];
                if (source.contains("shadow") && source.contains("baseline")) {
                    entry["shadow"] = source.at("shadow");
                    entry["baseline"] = source.at("baseline");
                }
            }
        }
        if (entry.value("last_saved", entry.value("baseline", "")) == raw && !entry.value("deleted", false)) return;
        if (!entry.contains("shadow")) entry["shadow"] = raw;
        if (!entry.contains("baseline")) entry["baseline"] = raw;
        std::string shadow = entry.at("shadow");
        long long shadow_revision = entry.value("revision", 0LL);
        for (const auto& pending : state["incoming"]) {
            const auto snapshot = pending.get<std::string>();
            const auto dto = json::parse(snapshot);
            if (dto.at("id") != id || dto.at("revision").get<long long>() < shadow_revision) continue;
            if (!dto.value("deleted", false)) shadow = snapshot_raw(snapshot);
            shadow_revision = dto.at("revision").get<long long>();
        }
        // Keep the post-import native baseline: all saved local deltas since that import
        // must survive a remote head that arrived while the editor was dirty.
        const std::string merged = overlay(shadow, entry.at("baseline"), raw);
        entry["name"] = preset.name;
        entry["last_saved"] = raw;
        entry["revision"] = shadow_revision;
        entry["deleted"] = false;
        owned[preset.name] = scope;
        save_owners();
        enqueue_operation(state, id, preset.name, merged, false);
        save();
    }

    void lifecycle(LifecycleEvent event, const std::string& type, const std::string& name, const std::string& source_name)
    {
        if (applying || (!enabled && !private_filament_sync.load()) || !Client::instance().linked() || state.is_null()) return;
        try {
            if (event == LifecycleEvent::PresetSaved) {
                if (const auto* preset = collection_for(bundle, type).find_preset(name, false))
                    capture(*preset, false, source_name);
            } else {
                const auto id = entry_for_name(name, type);
                if (id.empty() || state["entries"][id].value("deleted", false)) return;
                enqueue_operation(state, id, name, "", true);
                state["entries"][id]["deleted"] = true;
                save();
            }
            ticks = 4;
        } catch (...) {
            status = _L("Errant3D could not journal the saved preset. Sync is paused.");
            enabled = false;
        }
    }

    void queue_snapshot(const std::string& snapshot)
    {
        const auto dto = json::parse(snapshot);
        auto& pending = state["incoming"];
        for (auto it = pending.begin(); it != pending.end(); ++it) {
            const auto previous = json::parse(it->get<std::string>());
            if (previous.at("id") != dto.at("id")) continue;
            if (previous.at("revision").get<long long>() <= dto.at("revision").get<long long>()) *it = snapshot;
            return;
        }
        pending.push_back(snapshot);
    }

    bool parent_ready(const std::string& type, const std::string& name, const std::string& direct_parent)
    {
        std::set<std::string> visited{name};
        std::string parent = direct_parent;
        bool waiting = false;
        while (!parent.empty()) {
            if (!visited.insert(parent).second) {
                pending_status = _L("Errant3D cannot apply a preset inheritance cycle. The incoming change is retained.");
                return false;
            }
            bool queued_parent = false;
            for (const auto& pending : state["incoming"]) {
                const auto snapshot = pending.get<std::string>();
                const auto dto = json::parse(snapshot);
                if (dto.at("name") != parent || dto.value("type", "filament") != type) continue;
                if (dto.value("deleted", false)) return false;
                const auto raw = raw_members(snapshot_raw(snapshot));
                parent = raw.count("inherits") ? json::parse(raw.at("inherits")).get<std::string>() : "";
                queued_parent = true;
                waiting = true;
                break;
            }
            if (queued_parent) continue;
            const auto* preset = collection_for(bundle, type).find_preset2(parent, true);
            auto& owned = ownership(type);
            if (!preset || (owned.contains(preset->name) && owned.at(preset->name) != scope)) {
                pending_status = _L("Errant3D cannot find an available preset parent for this account. The incoming change is retained.");
                return false;
            }
            parent = preset->inherits();
        }
        return !waiting;
    }

    void restore_missing()
    {
        for (auto it = state["entries"].begin(); it != state["entries"].end(); ++it) {
            const auto& entry = it.value();
            const std::string type = entry.value("type", "filament");
            if (entry.value("deleted", false) || !entry.contains("shadow") || !entry.contains("revision") ||
                has_operation(state, it.key()) || collection_for(bundle, type).find_preset(entry.value("name", ""), false))
                continue;
            auto fields = raw_members(json({{"id", it.key()}, {"name", entry.at("name")},
                                           {"type", type}, {"revision", entry.at("revision")}, {"deleted", false}}).dump());
            fields["raw_config"] = entry.at("shadow").get<std::string>();
            queue_snapshot(raw_object(fields));
        }
        save();
    }

    bool apply_snapshot(const std::string& snapshot)
    {
        const auto dto = json::parse(snapshot);
        const std::string id = dto.at("id").get<std::string>();
        const std::string name = dto.at("name").get<std::string>();
        const std::string type = dto.value("type", "filament");
        const auto revision = dto.at("revision").get<long long>();
        auto& entry = state["entries"][id];
        if (!entry.is_object()) entry = json::object();
        if (entry.contains("type") && entry.at("type") != type)
            throw std::runtime_error("Errant3D profile changed its collection identity");
        entry["type"] = type;
        auto& collection = collection_for(bundle, type);
        auto& owned = ownership(type);
        if (revision <= entry.value("applied_revision", 0LL) &&
            (entry.value("deleted", false) || collection.find_preset(name, false))) return true;
        const bool active = collection.get_selected_preset().name == name;
        if (incoming_blocked(active, collection.current_is_dirty(), has_operation(state, id))) return false;
        const auto* existing = collection.find_preset(name, false);
        if (existing && (!eligible(*existing) || !owned.contains(name) || owned.at(name) != scope)) return false;
        const auto named_id = entry_for_name(name, type);
        if (existing && !named_id.empty() && named_id != id) {
            pending_status = _L("Errant3D retained an incoming preset because its name is already used by another saved preset.");
            return false;
        }
        if (dto.value("deleted", false)) {
            for (const auto& preset : collection)
                if (preset.inherits() == name) return false;
            const auto selected = collection.get_selected_preset().name;
            if (existing && !(active ? collection.delete_current_preset() : collection.delete_preset(name, true))) return false;
            if (existing && !active) collection.select_preset_by_name(selected, true);
            entry["deleted"] = true;
            entry["name"] = name;
        } else {
            const auto raw = snapshot_raw(snapshot);
            auto fields = raw_members(raw);
            // Validate native import identity; never guess an absent native version or parent.
            if (!valid_preset_identity(fields, type)) return false;
            if (fields.count("inherits")) {
                const auto parent = json::parse(fields.at("inherits"));
                if (!parent.is_string()) return false;
                if (!parent.get<std::string>().empty()) {
                    if (!parent_ready(type, name, parent.get<std::string>())) return false;
                }
            }
            fields["name"] = json(name).dump();
            const auto previous_name = entry.value("name", name);
            if (previous_name != name && collection.find_preset(previous_name, false)) {
                if (!entry.contains("retired_names")) entry["retired_names"] = json::array();
                if (std::find(entry["retired_names"].begin(), entry["retired_names"].end(), json(previous_name)) ==
                    entry["retired_names"].end())
                    entry["retired_names"].push_back(previous_name);
                save();
            }
            owned[name] = scope;
            save_owners();
            const auto staging = (boost::filesystem::path(root) / (random_uuid() + ".json")).string();
            if (write_file_atomically(staging, raw_object(fields), true))
                throw std::runtime_error("Cannot stage Errant3D import");
            struct RemoveStage {
                std::string file;
                ~RemoveStage() { boost::system::error_code ec; boost::filesystem::remove(file, ec); }
            } remove_stage{staging};
            if (!import_preset(bundle, staging, type)) return false;
            auto* preset = collection.find_preset(name, false);
            entry["name"] = name;
            entry["deleted"] = false;
            entry["shadow"] = raw;
            entry["baseline"] = read_file(preset->file);
            entry["last_saved"] = entry.at("baseline");
            owned[name] = scope;
            save_owners();
        }
        entry["revision"] = revision;
        entry["applied_revision"] = revision;
        return true;
    }

    void apply_incoming()
    {
        if (bundle.filaments.current_is_dirty() || bundle.prints.current_is_dirty() ||
            bundle.printers.current_is_dirty()) {
            if (!state["incoming"].empty())
                status = _L("Errant3D incoming presets are retained until the active edits are saved or discarded.");
            return;
        }
        applying = true;
        pending_status.clear();
        struct Reset { bool& value; ~Reset() { value = false; } } reset{applying};
        auto& incoming = state["incoming"];
        bool progress = true;
        bool changed = false;
        while (progress) {
            progress = false;
            for (auto it = incoming.begin(); it != incoming.end();) {
                if (apply_snapshot(it->get<std::string>())) {
                    it = incoming.erase(it);
                    progress = true;
                    changed = true;
                    save();
                } else ++it;
            }
        }
        bool retired_pending = false;
        for (auto& entry : state["entries"]) {
            if (!entry.contains("retired_names")) continue;
            auto& retired = entry["retired_names"];
            for (auto it = retired.begin(); it != retired.end();) {
                const std::string name = it->get<std::string>();
                const std::string type = entry.value("type", "filament");
                auto& collection = collection_for(bundle, type);
                auto& owned = ownership(type);
                if (entry.value("name", "") == name ||
                    !collection.find_preset(entry.value("name", ""), false)) {
                    ++it; retired_pending = true; continue;
                }
                bool required = false;
                for (const auto& preset : collection)
                    if (preset.inherits() == name) required = true;
                if (required) { retired_pending = true; ++it; continue; }
                if (collection.find_preset(name, false)) {
                    if (!owned.contains(name) || owned.at(name) != scope) { ++it; retired_pending = true; continue; }
                    auto selected = collection.get_selected_preset().name;
                    if (selected == name) selected = entry.at("name").get<std::string>();
                    if (!collection.delete_preset(name, true)) { ++it; retired_pending = true; continue; }
                    collection.select_preset_by_name(selected, true);
                }
                it = retired.erase(it);
                changed = true;
                save();
            }
        }
        if (changed) GUI::wxGetApp().load_current_presets();
        if (!incoming.empty())
            status = pending_status.empty() ?
                _L("Errant3D is waiting for saved edits, a preset parent, or a safe preset name. Incoming changes are retained.") :
                pending_status;
        else if (retired_pending)
            status = _L("Errant3D is retaining a renamed preset until its dependent presets have an available parent.");
    }

    void finish_cycle()
    {
        if (!work.valid() || work.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
        const auto result = work.get();
        for (const auto& operation : result.acknowledged) acknowledge_operation(state, operation);
        for (const auto& snapshot : result.snapshots) queue_snapshot(snapshot);
        for (const auto& completed : result.completed_requests) {
            auto& requests = state["complete"];
            requests.erase(std::remove(requests.begin(), requests.end(), json(completed)), requests.end());
        }
        state["cursor"] = result.cursor;
        if (!result.request_id.empty()) {
            if (!state.contains("pending_completions")) state["pending_completions"] = json::array();
            state["pending_completions"].push_back(result.request_id);
        }
        save(); // Atomic cursor + durable incoming snapshots, before any managed preset mutation.
        apply_incoming();
        bool retired_pending = false;
        for (const auto& entry : state["entries"])
            if (!entry.value("retired_names", json::array()).empty()) retired_pending = true;
        if (state["incoming"].empty() && state["outbox"].empty() && !retired_pending) {
            for (const auto& request : state.value("pending_completions", json::array()))
                state["complete"].push_back(request);
            state["pending_completions"] = json::array();
            save();
            status = _L("Errant3D printer, filament and process profiles are synchronized.");
            if (!enabled && !state["complete"].empty()) {
                const auto copy = state;
                work = std::async(std::launch::async, [copy] { return network_cycle(copy, true); });
            }
        }
    }

    void poll_link()
    {
        if (link_work.valid()) {
            if (link_work.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
            const auto response = link_work.get();
            if (response.contains("access_token")) {
                Client::instance().accept_tokens(origin, response, local);
                private_filament_sync.store(true);
                config.set("errant3d_private_presets", "true");
                config.set("errant3d_origin", origin);
                config.set("errant3d_account", Client::instance().account());
                config.set("errant3d_localhost_development", local ? "true" : "false");
                config.save();
                load_state();
                device_code.clear();
                verifier.clear();
                status = _L("Errant3D account linked. Automatic profile sync can now be enabled.");
                Service::instance().notify_account();
            }
        }
        if (device_code.empty()) return;
        if (std::chrono::steady_clock::now() >= link_deadline) {
            device_code.clear(); verifier.clear();
            status = _L("Errant3D account linking expired. Link the account again.");
            return;
        }
        if (ticks % link_interval == 0 && !link_work.valid()) {
            const auto server = origin, code = device_code, proof = verifier;
            const bool development = local;
            link_work = std::async(std::launch::async, [server, code, proof, development] {
                auto result = Client::public_request(server, "/api/desktop-links/token",
                    {{"device_code", code}, {"code_verifier", proof}}, development);
                return result.status == 202 ? json::object() : result.json();
            });
        }
    }

    void tick()
    {
        if (stopped || config.get_stealth_mode()) return;
        ++ticks;
        try {
            poll_link();
            finish_cycle();
            if (state.is_null() || work.valid() || (!manual_requested && (!enabled || ticks % 5 != 0)) ||
                !Client::instance().linked()) return;
            restore_missing();
            apply_incoming();
            for (const auto& type : {"printer", "filament", "process"})
                for (const auto& preset : collection_for(bundle, type)) capture(preset, true);
            const auto copy = state;
            work = std::async(std::launch::async, [copy] { return network_cycle(copy); });
            manual_requested = false;
            status = _L("Synchronizing Errant3D printer, filament and process profiles...");
        } catch (...) {
            status = _L("Errant3D could not synchronize. Saved operations and incoming changes are retained for retry.");
        }
    }

    void link_account(const std::string& server, bool development)
    {
        if (work.valid() || link_work.valid()) throw std::runtime_error("Errant3D is busy");
        enabled = false;
        config.set("errant3d_enabled", "false");
        config.save();
        origin = canonical_origin(server, development);
        local = development;
        verifier = pkce_verifier();
        const auto response = Client::public_request(origin, "/api/desktop-links",
            {{"client_name", "Errant3D"}, {"code_challenge", pkce_challenge(verifier)},
             {"scopes", {"slicer-presets", "cloud", "printers:read", "jobs:write", "printers:control"}}}, local).json();
        const std::string verification = response.at("verification_uri");
        if (verification.compare(0, origin.size() + 1, origin + "/") != 0 ||
            verification.find_first_of("\r\n\\") != std::string::npos)
            throw std::runtime_error("Errant3D verification origin mismatch");
        device_code = response.at("device_code");
        long long expires = 0;
        const auto expiry = response.at("expires_at");
        if (expiry.is_number_integer()) expires = expiry.get<long long>();
        else {
            std::string iso = expiry.get<std::string>();
            if (!iso.empty() && iso.back() == 'Z') iso.pop_back();
            if (iso.size() >= 6 && iso.substr(iso.size() - 6) == "+00:00") iso.resize(iso.size() - 6);
            if (const auto fraction = iso.find('.'); fraction != std::string::npos) iso.resize(fraction);
            wxDateTime date;
            if (!date.ParseISOCombined(wxString::FromUTF8(iso)))
                throw std::runtime_error("Invalid Errant3D link expiry");
            date.MakeFromTimezone(wxDateTime::UTC);
            expires = date.GetTicks();
        }
        const auto remaining = expires - static_cast<long long>(std::time(nullptr));
        if (remaining <= 0 || remaining > 3600) throw std::runtime_error("Invalid Errant3D link lifetime");
        link_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(remaining);
        link_interval = std::max(5U, std::min(60U, response.value("interval", 5U)));
        // TRN: %s is the short account-link approval code displayed in the browser.
        status = wxString::Format(_L("Approve Errant3D account-link code %s in your browser. Desktop credentials stay in the system credential store."),
                                  wxString::FromUTF8(response.at("user_code").get<std::string>()));
        wxLaunchDefaultBrowser(wxString::FromUTF8(verification));
    }
};

Service& Service::instance() { static Service service; return service; }
Service::~Service() = default;
bool Service::private_filaments() { return private_filament_sync.load(); }
bool Service::private_presets() { return private_filament_sync.load(); }
void Service::initialize_privacy(const AppConfig& config)
{
    if (config.get("errant3d_private_presets") == "true" || config.get("errant3d_private_filaments") == "true" ||
        config.get("errant3d_enabled") == "true")
        private_filament_sync.store(true);
}
void Service::start(PresetBundle& bundle, AppConfig& config)
{
    if (!m_impl) {
        try { m_impl = std::make_unique<Impl>(bundle, config); }
        catch (...) { initialize_privacy(config); }
    }
    notify_account();
}
void Service::stop() { m_impl.reset(); }

void Service::notify_account() const
{
    const auto& client = Client::instance();
    const auto account_scope = Community::account_namespace();
    auto& plugins = PluginManager::instance();
    plugins.set_cloud_user(account_scope);
    if (m_impl && m_impl->community_account != account_scope) {
        m_impl->community_account = account_scope;
        plugins.discover_plugins(false, true);
        m_impl->bundle.bundles.WriteLock();
        for (auto it = m_impl->bundle.bundles.m_bundles.begin(); it != m_impl->bundle.bundles.m_bundles.end();) {
            const auto owner = m_impl->config.get("errant3d_bundle_owner_" + it->first);
            if (!owner.empty() && owner != account_scope)
                it = m_impl->bundle.bundles.m_bundles.erase(it);
            else ++it;
        }
        m_impl->bundle.bundles.WriteUnlock();
        m_impl->refresh_community();
    }
    json message = {{"command", client.linked() ? "errant3d_userlogin" : "errant3d_useroffline"}};
    if (client.linked()) {
        const auto account = client.account();
        message["data"] = {{"avatar", ""}, {"name", "Errant3D"}, {"account", account}};
    }
    GUI::wxGetApp().run_script(wxString::Format("window.postMessage(%s)", wxString::FromUTF8(message.dump())));
}

void Service::sync_now(wxWindow* parent)
{
    if (!m_impl || !Client::instance().linked()) {
        show_settings(parent);
        return;
    }
    auto& impl = *m_impl;
    try {
        private_filament_sync.store(true);
        impl.config.set("errant3d_private_filaments", "true");
        impl.config.save();
        impl.manual_requested = true;
        impl.tick();
    } catch (const std::exception& error) {
        wxMessageBox(wxString::FromUTF8(error.what()), _L("Errant3D"), wxOK | wxICON_ERROR, parent);
    }
}

bool Service::unlink(wxWindow* parent)
{
    if (!m_impl) {
        show_settings(parent);
        return false;
    }
    auto& impl = *m_impl;
    if (impl.work.valid() || impl.link_work.valid()) {
        impl.status = _L("Errant3D is finishing a request. Try unlinking again shortly.");
        wxMessageBox(impl.status, _L("Errant3D"), wxOK | wxICON_INFORMATION, parent);
        return false;
    }
    try {
        Client::instance().unlink();
        impl.enabled = false;
        impl.manual_requested = false;
        impl.device_code.clear();
        impl.verifier.clear();
        impl.config.set("errant3d_enabled", "false");
        impl.config.save();
        impl.status = _L("Errant3D is unlinked. Private filament presets are not published to the official cloud.");
        notify_account();
        return true;
    } catch (const std::exception& error) {
        wxMessageBox(wxString::FromUTF8(error.what()), _L("Errant3D"), wxOK | wxICON_ERROR, parent);
        return false;
    }
}

void Service::open_dashboard(wxWindow* parent)
{
    if (!m_impl) {
        show_settings(parent);
        return;
    }
    if (!wxLaunchDefaultBrowser(wxString::FromUTF8(m_impl->origin + "/")))
        wxMessageBox(_L("Errant3D could not open the cloud dashboard in your browser."),
                     _L("Errant3D"), wxOK | wxICON_ERROR, parent);
}

void Service::show_settings(wxWindow* parent)
{
    if (!m_impl) {
        wxMessageBox(_L("Errant3D could not open its local journal or credential store. No credentials were stored in plaintext."),
                     _L("Errant3D"), wxOK | wxICON_ERROR, parent);
        return;
    }
    auto& impl = *m_impl;
    wxDialog dialog(parent, wxID_ANY, _L("Errant3D account and profile sync"));
    auto* layout = new wxBoxSizer(wxVERTICAL);
    layout->Add(new wxStaticText(&dialog, wxID_ANY, _L("Server origin (HTTPS, without a path or credentials)")), 0, wxALL, 8);
    auto* server = new wxTextCtrl(&dialog, wxID_ANY, wxString::FromUTF8(impl.origin), wxDefaultPosition, wxSize(580, -1));
    layout->Add(server, 0, wxEXPAND | wxALL, 8);
    auto* development = new wxCheckBox(&dialog, wxID_ANY, _L("Allow HTTP for an explicit localhost development server"));
    development->SetValue(impl.local);
    layout->Add(development, 0, wxALL, 8);
    auto* automatic = new wxCheckBox(&dialog, wxID_ANY, _L("Automatically sync saved user printer, filament and process profiles with Errant3D"));
    automatic->SetValue(impl.enabled);
    layout->Add(automatic, 0, wxALL, 8);
    auto* privacy = new wxStaticText(&dialog, wxID_ANY,
        _L("Errant3D profiles remain private to this account. Official-cloud profile uploads stay blocked after unlinking. Factory, bundle and project-embedded presets are excluded. Relink older desktop grants to approve all-profile and community access."));
    privacy->Wrap(580);
    layout->Add(privacy, 0, wxALL, 8);
    auto* message = new wxStaticText(&dialog, wxID_ANY, impl.status);
    message->Wrap(580);
    layout->Add(message, 0, wxALL, 8);
    auto* buttons = new wxBoxSizer(wxHORIZONTAL);
    auto* link = new wxButton(&dialog, wxID_ANY, _L("Link account"));
    auto* sync = new wxButton(&dialog, wxID_ANY, _L("Sync now"));
    auto* devices = new wxButton(&dialog, wxID_ANY, _L("Open Errant3D devices"));
    auto* unlink = new wxButton(&dialog, wxID_ANY, _L("Unlink account"));
    for (auto* button : {link, sync, devices, unlink}) buttons->Add(button, 0, wxALL, 4);
    layout->Add(buttons, 0, wxALL, 4);
    layout->Add(dialog.CreateButtonSizer(wxCLOSE), 0, wxEXPAND | wxALL, 8);
    dialog.SetSizerAndFit(layout);
    auto error = [&] { wxMessageBox(_L("Errant3D could not complete this action. Check the server origin, account approval and operating system credential store."),
                                    _L("Errant3D"), wxOK | wxICON_ERROR, &dialog); };
    link->Bind(wxEVT_BUTTON, [&](wxCommandEvent&) {
        try { impl.link_account(server->GetValue().ToUTF8().data(), development->GetValue()); } catch (...) { error(); }
    });
    automatic->Bind(wxEVT_CHECKBOX, [&](wxCommandEvent&) {
        try {
            if (automatic->GetValue() && !Client::instance().linked()) {
                automatic->SetValue(false); error(); return;
            }
            const bool wanted = automatic->GetValue();
            if (wanted) {
                private_filament_sync.store(true);
                impl.config.set("errant3d_private_filaments", "true");
            }
            impl.config.set("errant3d_enabled", wanted ? "true" : "false");
            impl.config.save();
            impl.enabled = wanted;
            impl.ticks = 4;
        } catch (...) { impl.enabled = false; automatic->SetValue(false); error(); }
    });
    sync->Bind(wxEVT_BUTTON, [&](wxCommandEvent&) {
        if (!Client::instance().linked()) { error(); return; }
        sync_now(&dialog);
    });
    devices->Bind(wxEVT_BUTTON, [&](wxCommandEvent&) {
        open_dashboard(&dialog);
    });
    unlink->Bind(wxEVT_BUTTON, [&](wxCommandEvent&) {
        if (Service::unlink(&dialog)) automatic->SetValue(false);
    });
    wxTimer refresh(&dialog);
    dialog.Bind(wxEVT_TIMER, [&](wxTimerEvent&) { message->SetLabel(impl.status); message->Wrap(580); dialog.Layout(); });
    refresh.Start(1000);
    dialog.ShowModal();
    refresh.Stop();
}
} // namespace Slic3r::Errant3D

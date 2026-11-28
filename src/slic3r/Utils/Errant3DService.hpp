#pragma once

#include <memory>
#include <string>

class wxWindow;
namespace Slic3r {
class AppConfig;
class PresetBundle;
namespace Errant3D {
// Imports only saved filament snapshots and refreshes the previously clean selection.
bool import_filament_preset(PresetBundle& bundle, std::string file);
bool import_preset(PresetBundle& bundle, std::string file, const std::string& type);

class Service {
public:
    static Service& instance();
    void start(PresetBundle& bundle, AppConfig& config);
    void stop();
    void show_settings(wxWindow* parent);
    void notify_account() const;
    void sync_now(wxWindow* parent);
    bool unlink(wxWindow* parent);
    void open_dashboard(wxWindow* parent);
    static bool private_filaments();
    static bool private_presets();
    static void initialize_privacy(const AppConfig& config);
    ~Service();
private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
}
}

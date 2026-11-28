#include "Errant3D.hpp"
#include "Errant3DClient.hpp"
#include "Errant3DCore.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/I18N.hpp"

#include <regex>
#include <stdexcept>
#include <utility>
#include <wx/arrstr.h>
#include <wx/utils.h>

namespace Slic3r {
namespace {
std::string printer_id(const nlohmann::json& value)
{
    const auto id = value.is_string() ? value.get<std::string>() : value.dump();
    if (!std::regex_match(id, std::regex("[1-9][0-9]*")) || std::stoll(id) <= 0)
        throw std::runtime_error("Invalid Errant3D printer ID");
    return id;
}
}

Errant3DHost::Errant3DHost(DynamicPrintConfig* config) :
    m_origin(config->opt_string("print_host")), m_printer(config->opt_string("printhost_port")),
    m_account(Errant3D::Client::instance().identity())
{
    const auto opening = m_printer.rfind('[');
    if (opening != std::string::npos && !m_printer.empty() && m_printer.back() == ']')
        m_printer = m_printer.substr(opening + 1, m_printer.size() - opening - 2);
}

void Errant3DHost::require_account() const
{
    const bool development = m_account.origin.compare(0, 7, "http://") == 0;
    if (m_account.account.empty() || Errant3D::canonical_origin(m_origin, development) != m_account.origin)
        throw std::runtime_error("Link the matching Errant3D account first");
}

wxString Errant3DHost::get_test_ok_msg() const { return _L("Connected to Errant3D. Printing always requires browser confirmation."); }
wxString Errant3DHost::get_test_failed_msg(wxString&) const { return _L("Could not connect to Errant3D. Open Errant3D account and filament sync to link this server."); }

bool Errant3DHost::test(wxString& message) const
{
    try {
        require_account();
        auto session = Errant3D::Client::instance().session(m_account);
        if (m_printer.empty()) session.request("GET", "/api/desktop/printers").json();
        else session.request("GET", "/api/desktop/printers/" +
             Http::url_encode(printer_id(m_printer)) + "/status").json();
        return true;
    } catch (...) {
        message = _L("Errant3D is unavailable or this desktop account does not have printer access.");
        return false;
    }
}

bool Errant3DHost::get_printers(wxArrayString& printers) const
{
    try {
        require_account();
        auto session = Errant3D::Client::instance().session(m_account);
        const auto devices = session.request("GET", "/api/desktop/printers").json();
        if (!devices.is_array()) return false;
        for (const auto& device : devices) {
            const auto id = printer_id(device.at("id"));
            const auto name = device.at("name").get<std::string>();
            printers.push_back(wxString::FromUTF8(name + " [" + id + "]"));
        }
        return true;
    } catch (...) { return false; }
}

PrintHostPostUploadActions Errant3DHost::get_post_upload_actions() const
{
    // This action opens review, never a printer start/control endpoint.
    return PrintHostPostUploadAction::StartPrint;
}

bool Errant3DHost::upload(PrintHostUpload data, ProgressFn progress, ErrorFn error, InfoFn info) const
{
    try {
        require_account();
        auto session = Errant3D::Client::instance().session(m_account);
        if (m_printer.empty() || (data.post_action != PrintHostPostUploadAction::None &&
                                  data.post_action != PrintHostPostUploadAction::StartPrint))
            throw std::runtime_error("Errant3D requires a selected printer and explicit browser review");
        const auto target_printer = std::stoll(printer_id(m_printer));
        const auto file = session.upload(data.source_path, data.upload_path.filename().string(),
                                                           std::move(progress)).json();
        const std::string operation_id = Errant3D::random_uuid();
        const auto job = session.request("POST", "/api/jobs",
            nlohmann::json({{"file_id", file.at("id")}, {"printer_id", target_printer},
                            {"operation_id", operation_id}}).dump()).json();
        const auto id = job.at("id").get<std::string>();
        if (!std::regex_match(id, std::regex("[0-9a-fA-F-]{36}")) ||
            job.at("state").get<std::string>() != "queued")
            throw std::runtime_error("Errant3D did not create an awaiting-confirmation job");
        const auto url = m_account.origin + "/#job=" + id;
        info("awaiting_confirmation", _L("Awaiting Errant3D browser confirmation; the printer has not started."));
        GUI::wxGetApp().CallAfter([url] { wxLaunchDefaultBrowser(wxString::FromUTF8(url)); });
        return true;
    } catch (...) {
        error(_L("Errant3D could not create the job. Check the dashboard before retrying; no print was started by OrcaSlicer."));
        return false;
    }
}
} // namespace Slic3r

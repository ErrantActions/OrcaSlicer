#pragma once

#include "PrintHost.hpp"
#include "Errant3DCore.hpp"
#include <string>

namespace Slic3r {
class Errant3DHost : public PrintHost {
public:
    explicit Errant3DHost(DynamicPrintConfig* config);
    const char* get_name() const override { return "Errant3D"; }
    bool can_test() const override { return true; }
    bool has_auto_discovery() const override { return false; }
    bool supports_multiple_printers() const override { return true; }
    std::string get_host() const override { return m_origin; }
    wxString get_test_ok_msg() const override;
    wxString get_test_failed_msg(wxString& message) const override;
    bool test(wxString& message) const override;
    bool get_printers(wxArrayString& printers) const override;
    PrintHostPostUploadActions get_post_upload_actions() const override;
    bool upload(PrintHostUpload data, ProgressFn progress, ErrorFn error, InfoFn info) const override;
private:
    void require_account() const;
    std::string m_origin;
    std::string m_printer;
    const Errant3D::AccountIdentity m_account;
};
}

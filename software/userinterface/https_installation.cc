#include "https_installation.h"
#ifdef ULTIMATE_PROVIDER_JOURNAL
#include <userinterface.h>
#include "provider_native_startup.h"
#endif

HttpsInstallationResult install_https_identity(UserInterface *ui,Flash *flash)
{
#ifdef ULTIMATE_PROVIDER_JOURNAL
    if (!ui || !flash) return HttpsInstallationResult::Unavailable;
    char domain[17]={};
    if (ui->string_box("Fresh ID (16 hex digits)",domain,16)<=0)
        return HttpsInstallationResult::Cancelled;
    if (ui->popup("New unique ID? Install and reboot?",BUTTON_YES | BUTTON_NO)!=BUTTON_YES)
        return HttpsInstallationResult::Cancelled;
    const char *message;
    switch (provider_journal_install_after_boot(*flash,domain)) {
    case JournalInstallStatus::Installed:
        ui->popup("ID installed. Cold boot required.",BUTTON_OK);
        return HttpsInstallationResult::Installed;
    case JournalInstallStatus::InvalidId:
        message="Use 16 hex digits, not all zero.";
        break;
    case JournalInstallStatus::DifferentFlash:
        message="Flash differs from boot device.";
        break;
    case JournalInstallStatus::UnsupportedLayout:
        message="Unsupported flash layout.";
        break;
    case JournalInstallStatus::ReadFailed:
        message="Cannot read HTTPS slots.";
        break;
    case JournalInstallStatus::Occupied:
        message="HTTPS slots contain data.";
        break;
    case JournalInstallStatus::WriteFailed:
        message="ID write or verification failed.";
        break;
    default:
        message="ID install locked for this boot.";
        break;
    }
    ui->popup(message,BUTTON_OK);
    return HttpsInstallationResult::Unavailable;
#else
    (void)ui; (void)flash;
    return HttpsInstallationResult::Unavailable;
#endif
}

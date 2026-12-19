#ifndef PROVIDER_INSTALL_STATUS_H
#define PROVIDER_INSTALL_STATUS_H

// Only Ready permits provisioning. A failed write may have changed flash.
enum class JournalInstallStatus {
    Unavailable, InvalidId, DifferentFlash, UnsupportedLayout, ReadFailed,
    Occupied, Ready, WriteFailed, Installed
};

#endif

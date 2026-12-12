#ifndef PROVIDER_FLASH_JOURNAL_H
#define PROVIDER_FLASH_JOURNAL_H
#include "provider_incarnation.h"
#include "provider_install_status.h"
class Flash;
namespace provider_control {
// Two explicitly reserved configuration sectors, serialized at startup before
// ConfigManager can allocate them. No automatic allocation or repair.
// Ordinary settings reset/import must never recreate an erased journal domain.
class FlashIncarnationJournal {
public:
    FlashIncarnationJournal(Flash&, unsigned slot_a, unsigned slot_b, uint64_t domain);
    IncarnationJournal journal() { return {this,reserve}; }
    // Installer-only provisioning into two completely erased sectors. The
    // caller must supply a new qualified domain, never a restored old domain.
    JournalInstallStatus provision_checked();
    bool provision() { return provision_checked()==JournalInstallStatus::Installed; }
    // Read-only discovery. Both complete records must agree on a nonzero domain
    // and have consecutive counters. Missing/corrupt records are never repaired.
    static bool installed_domain(Flash&, unsigned slot_a, unsigned slot_b, uint64_t&);
    static JournalInstallStatus inspect(Flash&, unsigned slot_a, unsigned slot_b);
private:
    Flash& flash_;
    unsigned slots_[2];
    uint64_t domain_;
    bool failed_;
    bool geometry(unsigned pages[2]);
    bool read(unsigned page, uint64_t& epoch, uint64_t& domain);
    bool write(unsigned page, uint64_t epoch, bool erase);
    static bool reserve(void*, uint64_t&);
    FlashIncarnationJournal(const FlashIncarnationJournal&) = delete;
    FlashIncarnationJournal& operator=(const FlashIncarnationJournal&) = delete;
};
}
#endif

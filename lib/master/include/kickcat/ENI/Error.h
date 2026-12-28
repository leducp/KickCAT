#ifndef KICKCAT_ENI_ERROR_H
#define KICKCAT_ENI_ERROR_H

#include <system_error>
#include <type_traits>

namespace kickcat::ENI
{
    /// Why the sequencer refuses an ENI, or the bus it drives.
    enum class Error
    {
        invalid_position = 1,   // AutoIncAddr matches no unique bus position
        missing_phys_addr,
        unsupported,            // valid, but not handled by the sequencer
        slave_count_mismatch,
        identity_mismatch,      // SII identity or explicit identification differs
        mailbox_mismatch,       // mailbox protocols or SM0/SM1 differ
        process_data_mismatch,  // the programmed process data differs from the ENI ProcessData
    };

    std::error_category const& eni_error_category();

    std::error_code make_error_code(Error e);
}

template<>
struct std::is_error_code_enum<kickcat::ENI::Error> : std::true_type
{ };

#endif

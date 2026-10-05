#include <string>

#include "kickcat/ENI/Error.h"

namespace kickcat::ENI
{
    namespace
    {
        class EniErrorCategory : public std::error_category
        {
        public:
            char const* name() const noexcept override
            {
                return "kickcat.eni";
            }

            std::string message(int ev) const override
            {
                switch (static_cast<Error>(ev))
                {
                    case Error::invalid_position:      { return "AutoIncAddr matches no unique bus position"; }
                    case Error::missing_phys_addr:     { return "missing PhysAddr";                           }
                    case Error::unsupported:           { return "not supported by the sequencer";             }
                    case Error::slave_count_mismatch:  { return "slave count differs from the ENI";           }
                    case Error::identity_mismatch:     { return "slave identity differs from the ENI";        }
                    case Error::mailbox_mismatch:      { return "mailbox differs from the ENI";               }
                    case Error::process_data_mismatch: { return "process data differs from the ENI";          }
                }
                return "unknown ENI error (" + std::to_string(ev) + ")";
            }
        };
    }

    std::error_category const& eni_error_category()
    {
        static EniErrorCategory category;
        return category;
    }

    std::error_code make_error_code(Error e)
    {
        return {static_cast<int>(e), eni_error_category()};
    }
}

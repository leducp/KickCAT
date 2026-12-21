#include "protocol.h"
#include "Error.h"
#include "kickcat/string_conversion.h"
#include <cstdio>
#include <string>
#include <stdexcept>

namespace kickcat
{
    constexpr nanoseconds ECAT_EPOCH_OFFSET = 10957 * 24h; // 1970-01-01 to 2000-01-01 (30 years + 7 leap days)

    nanoseconds since_ecat_epoch()
    {
        return since_unix_epoch() - ECAT_EPOCH_OFFSET;
    }

    nanoseconds to_unix_epoch(nanoseconds ecat_epoch)
    {
        return ecat_epoch + ECAT_EPOCH_OFFSET;
    }

    // ETG1000.6 and ETG1020 chapter 4 Description of AL Status Codes
    char const* ALStatus_to_string(int32_t code)
    {
        switch (code)
        {
            case 0x0000:    { return "no error"; }

            case 0x0001:    { return "No error code is defined for occurred error";         }
            case 0x0002:    { return "Less hardware memory, slave needs more memory";       }
            case 0x0003:    { return "Invalid device setup";                                }
            case 0x0004:    { return "Output/Input mapping is not valid for this hardware or software revision (0x1018:03)"; }
            case 0x0006:    { return "SII/EEPROM does not match the firmware";              }
            case 0x0007:    { return "Firmware update failure";                             }
            case 0x000E:    { return "License error";                                       }

            case 0x0011:    { return "Invalid requested state change";                      }
            case 0x0012:    { return "Unknown requested state change";                      }
            case 0x0013:    { return "Boot state not supported";                            }
            case 0x0014:    { return "No valid firmware";                                   }
            case 0x0015:    { return "Invalid mailbox configuration - bootstrap";           }
            case 0x0016:    { return "Invalid mailbox configuration - safeop";              }
            case 0x0017:    { return "Invalid Sync Manager configuration";                  }
            case 0x0018:    { return "No valid inputs available";                           }
            case 0x0019:    { return "No valid outputs available";                          }
            case 0x001A:    { return "Synchronization error";                               }
            case 0x001B:    { return "Sync manager watchdog";                               }
            case 0x001C:    { return "Invalid Sync Manager Types";                          }
            case 0x001D:    { return "SM configuration for output process data is invalid"; }
            case 0x001E:    { return "SM configuration for input process data is invalid";  }
            case 0x001F:    { return "Invalid Watchdog Configuration";                      }

            case 0x0020:    { return "Slave needs cold start";          }
            case 0x0021:    { return "Slave needs INIT";                }
            case 0x0022:    { return "Slave needs PREOP";               }
            case 0x0023:    { return "Slave needs SAFEOP";              }
            case 0x0024:    { return "Invalid Input Mapping";           }
            case 0x0025:    { return "Invalid Output Mapping";          }
            case 0x0026:    { return "Inconsistent Settings";           }
            case 0x0027:    { return "Freerun not supported";           }
            case 0x0028:    { return "Synchronization not supported";   }
            case 0x0029:    { return "Freerun needs 3 Buffer Mode";     }
            case 0x002A:    { return "Background Watchdog";             }
            case 0x002B:    { return "No Valid Inputs and Outputs";     }
            case 0x002C:    { return "Fatal Sync Error";                }
            case 0x002D:    { return "SyncSignal not received";         }

            case 0x0030:    { return "Invalid DC SYNC Configuration";   }
            case 0x0031:    { return "Invalid DC Latch Configuration";  }
            case 0x0032:    { return "PLL Error";                       }
            case 0x0033:    { return "DC Sync IO Error";                }
            case 0x0034:    { return "DC Sync Timeout Error";           }
            case 0x0035:    { return "DC Invalid Sync Cycle Time";      }
            case 0x0036:    { return "DC Sync0 Cycle Time";             }
            case 0x0037:    { return "DC Sync1 Cycle Time";             }

            case 0x0041:    { return "MBX_AOE"; }
            case 0x0042:    { return "MBX_EOE"; }
            case 0x0043:    { return "MBX_COE"; }
            case 0x0044:    { return "MBX_FOE"; }
            case 0x0045:    { return "MBX_SOE"; }
            case 0x004F:    { return "MBX_VOE"; }

            case 0x0050:    { return "EEPROM No Access";            }
            case 0x0051:    { return "EEPROM access error";         }
            case 0x0052:    { return "External hardware not ready"; }

            case 0x0060:    { return "Slave Restarted Locally"; }
            case 0x0061:    { return "Device Identification Value updated"; }

            case 0x0070:    { return "Detected module ident list does not match"; }

            case 0x0080:    { return "Supply voltage too low";      }
            case 0x0081:    { return "Supply voltage too high";     }
            case 0x0082:    { return "Temperature too low";         }
            case 0x0083:    { return "Temperature too high";        }

            case 0x00F0:    { return "Application Controller available"; }

            default:        { return "Unknown error code"; }
        }
    }

    char const* toString(State state)
    {
        uint8_t raw_state = state & 0xF;
        switch (raw_state)
        {
            case INVALID:     { return "invalid";     }
            case INIT:        { return "init";        }
            case PRE_OP:      { return "pre-op";      }
            case BOOT:        { return "boot";        }
            case SAFE_OP:     { return "safe-op";     }
            case OPERATIONAL: { return "operational"; }
            default:          { return "unknown";     }
        }
    }

    char const* toShortString(State state)
    {
        uint8_t raw_state = state & 0xF;
        switch (raw_state)
        {
            case INIT:        { return "INIT";    }
            case PRE_OP:      { return "PRE-OP";  }
            case BOOT:        { return "BOOT";    }
            case SAFE_OP:     { return "SAFE-OP"; }
            case OPERATIONAL: { return "OP";      }
            default:          { return "?";       }
        }
    }


    namespace transition
    {
        namespace
        {
            struct Entry
            {
                Type transition;
                char const* name;
                State from;
                State to;
            };

            constexpr Entry TABLE[] =
            {
                {IP, "IP", INIT,        PRE_OP     },
                {PS, "PS", PRE_OP,      SAFE_OP    },
                {PI, "PI", PRE_OP,      INIT       },
                {SP, "SP", SAFE_OP,     PRE_OP     },
                {SO, "SO", SAFE_OP,     OPERATIONAL},
                {SI, "SI", SAFE_OP,     INIT       },
                {OS, "OS", OPERATIONAL, SAFE_OP    },
                {OP, "OP", OPERATIONAL, PRE_OP     },
                {OI, "OI", OPERATIONAL, INIT       },
                {IB, "IB", INIT,        BOOT       },
                {BI, "BI", BOOT,        INIT       },
                {II, "II", INIT,        INIT       },
                {PP, "PP", PRE_OP,      PRE_OP     },
                {SS, "SS", SAFE_OP,     SAFE_OP    },
                {PO, "PO", PRE_OP,      OPERATIONAL},
            };
        }

        char const* toString(Type t)
        {
            if (t == NONE)
            {
                return "NONE";
            }
            for (auto const& entry : TABLE)
            {
                if (entry.transition == t)
                {
                    return entry.name;
                }
            }
            return "unknown";
        }

        result<Type> fromString(std::string_view text)
        {
            for (auto const& entry : TABLE)
            {
                if (text == entry.name)
                {
                    return entry.transition;
                }
            }
            return unexpected{std::make_error_code(std::errc::invalid_argument)};
        }

        result<Type> between(State from, State to)
        {
            for (auto const& entry : TABLE)
            {
                if ((entry.from == from) and (entry.to == to))
                {
                    return entry.transition;
                }
            }
            return unexpected{std::make_error_code(std::errc::no_such_file_or_directory)};
        }
    }


    char const* toString(Command cmd)
    {
        switch (cmd)
        {
            case Command::NOP : { return "No Operation";                                     }
            case Command::APRD: { return "Auto increment Physical Read";                     }
            case Command::APWR: { return "Auto increment Physical Write";                    }
            case Command::APRW: { return "Auto increment Physical Read/Write";               }
            case Command::FPRD: { return "Configured address Physical Read";                 }
            case Command::FPWR: { return "Configured address Physical Write";                }
            case Command::FPRW: { return "Configured address Physical Read/Write";           }
            case Command::BRD : { return "Broadcast Read";                                   }
            case Command::BWR : { return "Broadcast Write";                                  }
            case Command::BRW : { return "Broadcast Read/Write";                             }
            case Command::LRD : { return "Logical Read";                                     }
            case Command::LWR : { return "Logical Write";                                    }
            case Command::LRW : { return "Logical Read/Write";                               }
            case Command::ARMW: { return "Auto increment physical Read Multiple Write";      }
            case Command::FRMW: { return "Configured address Physical Read Multiple Write";  }
            default:            { return "unknown command";                                  }
        }
    }

    std::string toString(ErrorCounters const& error_counters)
    {
        std::string os;
        for (int32_t i = 0; i < 4; ++i)
        {
            os += "Port " + toDec(i) + " \n";
            os += "  invalid frame:  " + toDec(error_counters.rx[i].invalid_frame) + " \n";
            os += "  physical layer: " + toDec(error_counters.rx[i].physical_layer) + " \n";
            os += "  forwarded:      " + toDec(error_counters.forwarded[i]) + " \n";
            os += "  lost link:      " + toDec(error_counters.lost_link[i]) + " \n";
        }
        os += " \n";
        return os;
    }


    bool DLStatus::physicalLink(int port) const
    {
        switch (port)
        {
            case 0:  { return PL_port0; }
            case 1:  { return PL_port1; }
            case 2:  { return PL_port2; }
            case 3:  { return PL_port3; }
            default: { return false; }
        }
    }

    bool DLStatus::communication(int port) const
    {
        switch (port)
        {
            case 0:  { return COM_port0; }
            case 1:  { return COM_port1; }
            case 2:  { return COM_port2; }
            case 3:  { return COM_port3; }
            default: { return false; }
        }
    }

    bool DLStatus::loop(int port) const
    {
        switch (port)
        {
            case 0:  { return LOOP_port0; }
            case 1:  { return LOOP_port1; }
            case 2:  { return LOOP_port2; }
            case 3:  { return LOOP_port3; }
            default: { return false; }
        }
    }

    std::string toString(DLStatus const& dl_status)
    {
        std::string os;

        os += "PDI Operational:  "          + toDec(dl_status.PDI_op) + " \n";
        os += "PDI Watchdog Status : "      + toDec(dl_status.PDI_watchdog) + " \n";
        os += "Enhanced Link Detection :  " + toDec(dl_status.EL_detection) + " \n";
        os += "Reserved :  "                + toDec(dl_status.reserved) + " \n";

        for (int i = 0; i < 4; ++i)
        {
            os += "Port " + toDec(i) + ": \n";
            os += "  Physical Link :  " + toDec(dl_status.physicalLink(i)) + " \n";
            os += "  Communications : " + toDec(dl_status.communication(i)) + " \n";
            os += "  Loop Function :  " + toDec(dl_status.loop(i)) + " \n";
        }

        return os;
    }


    std::string toString(eeprom::GeneralEntry const& general_entry)
    {
        std::string os;
        os += "group_info_id: "           + toDec(general_entry.group_info_id) + " \n";
        os += "image_name_id: "           + toDec(general_entry.image_name_id) + " \n";
        os += "device_order_id: "         + toDec(general_entry.device_order_id) + " \n";
        os += "device_name_id: "          + toDec(general_entry.device_name_id) + " \n";
        os += "reserved_A: "              + toDec(general_entry.reserved_A) + " \n";
        os += "FoE_details: "             + toDec(general_entry.FoE_details) + " \n";
        os += "EoE_details: "             + toDec(general_entry.EoE_details) + " \n";
        os += "SoE_channels: "            + toDec(general_entry.SoE_channels) + " \n";
        os += "DS402_channels: "          + toDec(general_entry.DS402_channels) + " \n";
        os += "SysmanClass: "             + toDec(general_entry.SysmanClass) + " \n";
        os += "flags: "                   + toDec(general_entry.flags) + " \n";
        os += "current_on_ebus: "         + toDec(general_entry.current_on_ebus) + " \n"; // mA, negative means feeding current
        os += "group_info_id_dup: "       + toDec(general_entry.group_info_id_dup) + " \n";
        os += "reserved_B: "              + toDec(general_entry.reserved_B) + " \n";
        os += "physical_memory_address: " + toDec(general_entry.physical_memory_address) + " \n";
        os += "port_0: %04x "             + toDec(general_entry.port_0) + " \n";
        os += "port_1: %04x "             + toDec(general_entry.port_1) + " \n";
        os += "port_2: %04x "             + toDec(general_entry.port_2) + " \n";
        os += "port_3: %04x "             + toDec(general_entry.port_3) + " \n";
        return os;
    }


    std::string toString(DatagramHeader const& header)
    {
        std::string os;
        os += "Header \n";
        os += "  Command :   ";
        os += toString(Command(header.command));
        os += "\n";
        os += "  index :  "     + toDec(header.index) + "\n";
        os += "  length :  "    + toDec(header.len) + "\n";
        os += "  circulating  " + toDec(header.circulating) + "\n";
        os += "  multiple  "    + toDec(header.multiple) + "\n";
        os += "  IRQ  "         + toDec(header.irq) + "\n";
        return os;
    }


    namespace SyncManager
    {
        char const* toString(Type const& type)
        {
            switch (type)
            {
                case Unused:     { return "Unused";                    }
                case MailboxOut: { return "MailboxOut";                }
                case MailboxIn:  { return "MailboxIn" ;                }
                case Output:     { return "Output (Master to Slave)";  }
                case Input:      { return "Input  (Slave to Master)";  }
                default:         { return "unknown";                   }
            }
        }

        void fromString(std::string_view text, Type& out)
        {
            if (text == "MBoxOut") { out = MailboxOut; return; }
            if (text == "MBoxIn")  { out = MailboxIn;  return; }
            if (text == "Outputs") { out = Output;     return; }
            if (text == "Inputs")  { out = Input;      return; }
            // ETG.2000 <Sm> values: process data over a Dynamic Process Data Channel.
            if (text == "DynamicOutputs") { out = Output; return; }
            if (text == "DynamicInputs")  { out = Input;  return; }

            std::string what = "SyncManager::Type: unknown text '";
            what.append(text);
            what += "'";
            throw std::invalid_argument(what);
        }
    }

    namespace fmmu
    {
        char const* toString(Type const& type)
        {
            switch (type)
            {
                case Unused:    { return "Unused";    }
                case Outputs:   { return "Outputs";   }
                case Inputs:    { return "Inputs";    }
                case MBoxState: { return "MBoxState"; }
                default:        { return "unknown";   }
            }
        }

        void fromString(std::string_view text, Type& out)
        {
            if (text == "Outputs")   { out = Outputs;   return; }
            if (text == "Inputs")    { out = Inputs;    return; }
            if (text == "MBoxState") { out = MBoxState; return; }
            // ETG.2000 <Fmmu> values: Rx/TxPDO over a Dynamic Process Data Channel.
            if (text == "DynamicOutputs") { out = Outputs; return; }
            if (text == "DynamicInputs")  { out = Inputs;  return; }

            std::string what = "fmmu::Type: unknown text '";
            what.append(text);
            what += "'";
            throw std::invalid_argument(what);
        }
    }


    uint16_t computeWatchdogTime(nanoseconds watchdog, nanoseconds precision)
    {
        auto const wdg_time = watchdog / precision;
        if ((wdg_time < 0) or (wdg_time > UINT16_MAX))
        {
            THROW_ERROR("Invalid watchdog");
        }

        return static_cast<uint16_t>(wdg_time);
    }

    template<> mailbox::Header* pointData<mailbox::Header, uint8_t>(uint8_t* base_address)
    {
        return reinterpret_cast<mailbox::Header*>(base_address);
    }
    template<> mailbox::Header const* pointData<mailbox::Header, uint8_t>(uint8_t const* base_address)
    {
        return reinterpret_cast<mailbox::Header const*>(base_address);
    }

    template<> EthernetHeader* pointData<EthernetHeader, uint8_t>(uint8_t* base_address)
    {
        return reinterpret_cast<EthernetHeader*>(base_address);
    }
    template<> EthernetHeader const* pointData<EthernetHeader, uint8_t>(uint8_t const* base_address)
    {
        return reinterpret_cast<EthernetHeader const*>(base_address);
    }
    template<> EthernetHeader* pointData<EthernetHeader, void>(void* base_address)
    {
        return reinterpret_cast<EthernetHeader*>(base_address);
    }
    template<> EthernetHeader const* pointData<EthernetHeader, void>(void const* base_address)
    {
        return reinterpret_cast<EthernetHeader const*>(base_address);
    }

    namespace mailbox
    {
        char const* toString(mailbox::Type type)
        {   switch (type)
            {
                case mailbox::ERR: { return "ERR";      }
                case mailbox::AoE: { return "AoE";      }
                case mailbox::EoE: { return "EoE";      }
                case mailbox::CoE: { return "CoE";      }
                case mailbox::FoE: { return "FoE";      }
                case mailbox::SoE: { return "SoE";      }
                case mailbox::VoE: { return "VoE";      }
                default:           { return "Unknown";  }
            }
        }
    }

    namespace mailbox::Error
    {
        char const* toString(uint16_t code)
        {
            switch (code)
            {
                case SYNTAX:                { return "Invalid syntax (mailbox header)";         }
                case UNSUPPORTED_PROTOCOL:  { return "Protocol unsupported";                    }
                case INVALID_CHANNEL:       { return "Invalid channel value";                   }
                case SERVICE_NOT_SUPPORTED: { return "Service is not supported";                }
                case INVALID_HEADER:        { return "Invalid header (mailbox header is good)"; }
                case SIZE_TOO_SHORT:        { return "Too few received bytes";                  }
                case NO_MORE_MEMORY:        { return "Protocol cannot be processed due to limited resources"; }
                case INVALID_SIZE:          { return "Data size is inconsistent";               }
                case SERVICE_IN_WORK:       { return "Mailbox service already in use.";         }
                default:                    { return "Unknown mailbox error code";              }
            }
        }
    }
}

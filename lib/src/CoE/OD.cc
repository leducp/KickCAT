#include <cstdio>
#include <string>
#include <algorithm>
#include <string_view>

#include "kickcat/CoE/OD.h"
#include "kickcat/string_conversion.h"

namespace kickcat::CoE
{
    char const* toString(enum ObjectCode code)
    {
        switch (code)
        {
            case ObjectCode::NIL:       { return "NULL";      }
            case ObjectCode::DOMAIN:    { return "DOMAIN";    }
            case ObjectCode::DEFTYPE:   { return "DEFTYPE";   }
            case ObjectCode::DEFSTRUCT: { return "DEFSTRUCT"; }
            case ObjectCode::VAR:       { return "VAR";       }
            case ObjectCode::ARRAY:     { return "ARRAY";     }
            case ObjectCode::RECORD:    { return "RECORD";    }
            default:                    { return "Invalid";   }
        }
    }

    char const* toString(DataType type)
    {
        switch (type)
        {
            case DataType::BOOLEAN:         { return "boolean";         }
            case DataType::BYTE:            { return "byte";            }
            case DataType::WORD:            { return "word";            }
            case DataType::DWORD:           { return "dword";           }

            case DataType::BIT2:            { return "bit 2";           }
            case DataType::BIT3:            { return "bit 3";           }
            case DataType::BIT4:            { return "bit 4";           }
            case DataType::BIT5:            { return "bit 5";           }
            case DataType::BIT6:            { return "bit 6";           }
            case DataType::BIT7:            { return "bit 7";           }
            case DataType::BIT8:            { return "bit 8";           }
            case DataType::BIT9:            { return "bit 9";           }
            case DataType::BIT10:           { return "bit 10";          }
            case DataType::BIT11:           { return "bit 11";          }
            case DataType::BIT12:           { return "bit 12";          }
            case DataType::BIT13:           { return "bit 13";          }
            case DataType::BIT14:           { return "bit 14";          }
            case DataType::BIT15:           { return "bit 15";          }
            case DataType::BIT16:           { return "bit 16";          }

            case DataType::BITARR8 :        { return "bit array 8";     }
            case DataType::BITARR16:        { return "bit array 16";    }
            case DataType::BITARR32:        { return "bit array 32";    }

            case DataType::TIME_OF_DAY:     { return "time of day";     }
            case DataType::TIME_DIFFERENCE: { return "time difference"; }

            case CoE::DataType::REAL32:     { return "real 32";         }
            case CoE::DataType::REAL64:     { return "real 64";         }

            case DataType::INTEGER8 :       { return "integer 8";       }
            case DataType::INTEGER16:       { return "integer 16";      }
            case DataType::INTEGER24:       { return "integer 24";      }
            case DataType::INTEGER32:       { return "integer 32";      }
            case DataType::INTEGER40:       { return "integer 40";      }
            case DataType::INTEGER48:       { return "integer 48";      }
            case DataType::INTEGER56:       { return "integer 56";      }
            case DataType::INTEGER64:       { return "integer 64";      }

            case DataType::UNSIGNED8 :      { return "unsigned 8";      }
            case DataType::UNSIGNED16:      { return "unsigned 16";     }
            case DataType::UNSIGNED24:      { return "unsigned 24";     }
            case DataType::UNSIGNED32:      { return "unsigned 32";     }
            case DataType::UNSIGNED40:      { return "unsigned 40";     }
            case DataType::UNSIGNED48:      { return "unsigned 48";     }
            case DataType::UNSIGNED56:      { return "unsigned 56";     }
            case DataType::UNSIGNED64:      { return "unsigned 64";     }

            case DataType::VISIBLE_STRING:  { return "visible string";  }
            case DataType::OCTET_STRING:    { return "octet string ";   }
            case DataType::UNICODE_STRING:  { return "unicode string";  }
            case DataType::GUID:            { return "GUID";            }

            case DataType::ARRAY_OF_INT:    { return "array of int";    }
            case DataType::ARRAY_OF_SINT:   { return "array of sint";   }
            case DataType::ARRAY_OF_DINT:   { return "array of dint";   }
            case DataType::ARRAY_OF_UDINT:  { return "array of udint";  }

            case DataType::PDO_MAPPING:     { return "PDO Mapping";     }
            case DataType::SDO_PARAMETER:   { return "SDO Parameter";   }
            case DataType::IDENTITY:        { return "Identity";        }

            case DataType::COMMAND_PAR:             { return "CommandPar";          }
            case DataType::PDO_PARAMETER:           { return "PDO Parameter";       }
            case DataType::ENUM:                    { return "Enum";                }
            case DataType::SM_SYNCHRONISATION:      { return "SMSynchronisation";   }
            case DataType::RECORD:                  { return "Record";              }
            case DataType::BACKUP_PARAMETER:        { return "BackupParameter";     }
            case DataType::MODULAR_DEVICE_PROFILE:  { return "ModularDeviceProfile";}
            case DataType::ERROR_SETTING:           { return "ErrorSetting";        }
            case DataType::DIAGNOSIS_HISTORY:       { return "DiagnosisHistory";    }
            case DataType::EXTERNAL_SYNC_STATUS:    { return "ExternalSyncStatus";  }
            case DataType::EXTERNAL_SYNC_SETTINGS:  { return "ExternalSyncSettings";}
            case DataType::DEFTYPE_FSOEFRAME:       { return "DefTypeFSOEFrame";    }
            case DataType::DEFTYPE_FSOECOMMPAR:     { return "DefTypeFSOECommPar";  }

            default: { return "Unknown data type"; }
        }
    }

    result<DataType> dataTypeFromLabel(std::string_view label)
    {
        struct Label
        {
            std::string_view text;
            DataType type;
        };
        constexpr std::array<Label, 29> LABELS = {{
            {"BOOL",   DataType::BOOLEAN    },
            {"BYTE",   DataType::BYTE       },
            {"WORD",   DataType::WORD       },
            {"DWORD",  DataType::DWORD      },
            {"SINT",   DataType::INTEGER8   },
            {"INT",    DataType::INTEGER16  },
            {"INT24",  DataType::INTEGER24  },
            {"DINT",   DataType::INTEGER32  },
            {"INT40",  DataType::INTEGER40  },
            {"INT48",  DataType::INTEGER48  },
            {"INT56",  DataType::INTEGER56  },
            {"LINT",   DataType::INTEGER64  },
            {"USINT",  DataType::UNSIGNED8  },
            {"UINT",   DataType::UNSIGNED16 },
            {"UINT24", DataType::UNSIGNED24 },
            {"UDINT",  DataType::UNSIGNED32 },
            {"UINT40", DataType::UNSIGNED40 },
            {"UINT48", DataType::UNSIGNED48 },
            {"UINT56", DataType::UNSIGNED56 },
            {"ULINT",  DataType::UNSIGNED64 },
            {"REAL",   DataType::REAL32     },
            {"LREAL",  DataType::REAL64     },
            {"BIT2",   DataType::BIT2       },
            {"BIT3",   DataType::BIT3       },
            {"BIT4",   DataType::BIT4       },
            {"BIT5",   DataType::BIT5       },
            {"BIT6",   DataType::BIT6       },
            {"BIT7",   DataType::BIT7       },
            {"BIT8",   DataType::BIT8       },
        }};

        for (auto const& l : LABELS)
        {
            if (l.text == label)
            {
                return l.type;
            }
        }
        return unexpected{std::make_error_code(std::errc::no_such_file_or_directory)};
    }

    std::string Entry::dataToString() const
    {
        if (data == nullptr)
        {
            return "nullptr";
        }

        char buf[64];
        switch (type)
        {
            case CoE::DataType::INTEGER8:
            case CoE::DataType::UNSIGNED8:
            case CoE::DataType::BYTE:
            case CoE::DataType::BOOLEAN:
            {
                // A uint8_t rendered as a stream would print an ASCII character; widen it.
                uint16_t uint8Wrapper = *static_cast<uint8_t const *>(data);
                return toDec(uint8Wrapper);
            }
            case CoE::DataType::INTEGER16:  { return toDec(*static_cast<int16_t  const *>(data)); }
            case CoE::DataType::UNSIGNED16: { return toDec(*static_cast<uint16_t const *>(data)); }
            case CoE::DataType::INTEGER32:  { return toDec(*static_cast<int32_t  const *>(data)); }
            case CoE::DataType::UNSIGNED32: { return toDec(*static_cast<uint32_t const *>(data)); }
            case CoE::DataType::REAL32:
            {
                std::snprintf(buf, sizeof(buf), "%g", static_cast<double>(*static_cast<float const *>(data)));
                return std::string(buf);
            }
            case CoE::DataType::INTEGER64:  { return toDec(*static_cast<int64_t  const *>(data)); }
            case CoE::DataType::UNSIGNED64: { return toDec(*static_cast<uint64_t const *>(data)); }
            case CoE::DataType::REAL64:
            {
                std::snprintf(buf, sizeof(buf), "%.16g", *static_cast<double const *>(data));
                return std::string(buf);
            }
            case CoE::DataType::VISIBLE_STRING:
            {
                char const* rawString = static_cast<char const*>(data);
                std::string_view strResult{rawString, static_cast<std::string_view::size_type>(bitlen / 8)};
                std::string_view::size_type nul = strResult.find('\0');
                if (nul != std::string_view::npos)
                {
                    strResult = strResult.substr(0, nul);
                }
                return std::string(strResult);
            }
            default:
            {
                return "no rendered";
            }
        }
    }

    std::string toString(Entry const& entry)
    {
        std::string result;

        result += "  * Subindex " + toDec(static_cast<int>(entry.subindex)) + "\n";
        result += "      Desc:   " + entry.description + "\n";
        result += "      Type:   ";
        result += toString(entry.type);
        result += "\n";
        result += "      BitLen: " + toDec(entry.bitlen) + "\n";
        result += "      BitOff: " + toDec(entry.bitoff) + "\n";
        result += "      Access: " + Access::toString(entry.access) + "\n";
        result += "      Data:   " + entry.dataToString();

        return result;
    }


    std::string toString(Object const& object)
    {
        std::string result;

        result += "Object 0x" + toHex(object.index) + "\n";
        result += "  Name:         " + object.name + "\n";
        result += "  Code:         ";
        result += toString(object.code);
        result += "\n";
        result += "  Max subindex: " + toDec(object.entries.size()) + "\n";

        for (auto const& entry : object.entries)
        {
            result += toString(entry) + "\n";
        }

        return result;
    }


    std::string Access::toString(uint16_t access)
    {
        std::string result = "";
        if (access == 0)
        {
            return result;
        }

        if (access & Access::READ)
        {
            result += "read(";
            if (access & Access::READ_PREOP)  { result += "PreOP,";  }
            if (access & Access::READ_SAFEOP) { result += "SafeOP,"; }
            if (access & Access::READ_OP)     { result += "OP,";     }
            result.back() = ')';
            result += ", ";
        }

        if (access & Access::WRITE)
        {
            result += "write(";
            if (access & Access::WRITE_PREOP)  { result += "PreOP,";  }
            if (access & Access::WRITE_SAFEOP) { result += "SafeOP,"; }
            if (access & Access::WRITE_OP)     { result += "OP,";     }
            result.back() = ')';
            result += ", ";
        }

        if (access & Access::RxPDO)   { result += "RxPDO, ";   }
        if (access & Access::TxPDO)   { result += "TxPDO, ";   }
        if (access & Access::BACKUP)  { result += "Backup, ";  }
        if (access & Access::SETTING) { result += "Setting, "; }

        // remove last ", "
        result.pop_back();
        result.pop_back();

        return result;
    }

    Entry::Entry(uint8_t subindex_in, uint16_t bitlen_in, uint16_t bitoff_in, uint16_t access_in, DataType type_in, std::string const& description_in)
        : subindex{subindex_in}
        , bitlen{bitlen_in}
        , bitoff{bitoff_in}
        , access{access_in}
        , type{type_in}
        , description{description_in}
        , data{nullptr}
    {

    }


    Entry::~Entry()
    {
        if (data != nullptr and not is_mapped)
        {
            std::free(data);
        }
    }


    Entry::Entry(Entry&& other)
    {
        *this = std::move(other);
    }

    Entry& Entry::operator=(Entry&& other)
    {
        if (this != &other)
        {
            if (data != nullptr and not is_mapped)
            {
                std::free(data);
            }

            subindex    = other.subindex;
            bitlen      = other.bitlen;
            bitoff      = other.bitoff;
            access      = other.access;
            type        = other.type;
            description = std::move(other.description);
            data        = other.data;
            is_mapped   = other.is_mapped;

            other.data = nullptr;
            other.is_mapped = false;
        }

        return *this;
    }


    std::tuple<Object*, Entry*> findObject(Dictionary& dict, uint16_t index, uint8_t subindex)
    {
        auto object_it = std::find_if(dict.begin(), dict.end(), [index](Object const& object)
        {
            return (object.index == index);
        });

        if (object_it == dict.end())
        {
            return {nullptr, nullptr};
        }

        auto entry_it = std::find_if(object_it->entries.begin(), object_it->entries.end(), [subindex](Entry const& entry)
        {
            return (entry.subindex == subindex);
        });

        if (entry_it == object_it->entries.end())
        {
            return {&(*object_it), nullptr};
        }

        return {&(*object_it), &(*entry_it)};
    }


    std::vector<std::string> validateDictionary(Dictionary const& dict)
    {
        std::vector<std::string> problems;

        auto where = [](uint16_t index, int subindex)
        {
            std::string s = "0x";
            s += toHex(index);
            s += ".";
            s += toDec(subindex);
            return s;
        };

        for (auto const& object : dict)
        {
            bool const is_complex = (object.code == ObjectCode::ARRAY) or (object.code == ObjectCode::RECORD);
            if (is_complex)
            {
                if (object.entries.empty())
                {
                    problems.push_back("Object " + where(object.index, 0) + " (" + toString(object.code)
                        + ") has no entries: complete access dereferences subindex 0");
                }
                else if (object.entries.front().data == nullptr)
                {
                    problems.push_back("Object " + where(object.index, 0)
                        + ": subindex 0 (entry count) has null data: complete access dereferences null");
                }
            }

            for (auto const& entry : object.entries)
            {
                bool const readable = (entry.access & Access::READ) != 0;
                bool const writable = (entry.access & Access::WRITE) != 0;
                if ((readable or writable) and (entry.bitlen != 0) and (entry.data == nullptr))
                {
                    char const* how = "writable";
                    if (readable)
                    {
                        how = "readable";
                    }
                    problems.push_back("Entry " + where(object.index, entry.subindex) + " is " + how
                        + " (" + Access::toString(entry.access) + ") but has null data: an SDO access dereferences null");
                }
            }
        }

        return problems;
    }

    void materializeStorage(Dictionary& dict)
    {
        auto ensure = [](Entry& entry)
        {
            if ((entry.data != nullptr) or (entry.bitlen == 0))
            {
                return;
            }
            std::size_t size = (entry.bitlen + 7) / 8;
            if (size == 0)
            {
                size = 1;
            }
            entry.data = std::calloc(1, size);
        };

        for (auto& object : dict)
        {
            bool const is_complex = (object.code == ObjectCode::ARRAY) or (object.code == ObjectCode::RECORD);
            // Complete access dereferences subindex 0 regardless of its access bits.
            if (is_complex and not object.entries.empty())
            {
                ensure(object.entries.front());
            }

            for (auto& entry : object.entries)
            {
                if ((entry.access & (Access::READ | Access::WRITE)) != 0)
                {
                    ensure(entry);
                }
            }
        }
    }
}

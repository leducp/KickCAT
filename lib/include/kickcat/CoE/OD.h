#ifndef KICKCAT_COE_OD_H
#define KICKCAT_COE_OD_H

#include <array>
#include <vector>
#include <string>
#include <string_view>
#include <cstring>
#include <cstdint>
#include <tuple>
#include <functional>

#include "kickcat/Result.h"

#ifdef _MSC_VER
// The <math.h> of MSVC defines the legacy matherr() macro DOMAIN
#include <cmath>
#undef DOMAIN
#endif

namespace kickcat::CoE
{
    // ETG 1000.5 chapter 5 Data type ASE (Application Service Element) and ETG 1020 Base Data Types
    enum class ObjectCode : uint8_t
    {
        NIL       = 0x00,    // An object with no data fields
        DOMAIN    = 0x02,
        DEFTYPE   = 0x05,
        DEFSTRUCT = 0x06,
        VAR       = 0x07,
        ARRAY     = 0x08,
        RECORD    = 0x09
    };
    char const* toString(enum ObjectCode code);

    // ETG 1000.5 chapter 5 Data type ASE (Application Service Element) and ETG 1020 Base Data Types
    enum class DataType: uint16_t
    {
        UNKNOWN         = 0x0000,   // custom, to handle unsupported types by the stack
        BOOLEAN         = 0x0001,

        BYTE            = 0x001E,
        WORD            = 0x001F,
        DWORD           = 0x0020,

        BIT2            = 0x0031,
        BIT3            = 0x0032,
        BIT4            = 0x0033,
        BIT5            = 0x0034,
        BIT6            = 0x0035,
        BIT7            = 0x0036,
        BIT8            = 0x0037,
        BIT9            = 0x0038,
        BIT10           = 0x0039,
        BIT11           = 0x003A,
        BIT12           = 0x003B,
        BIT13           = 0x003C,
        BIT14           = 0x003D,
        BIT15           = 0x003E,
        BIT16           = 0x003F,

        BITARR8         = 0x002D,
        BITARR16        = 0x002E,
        BITARR32        = 0x002F,

        TIME_OF_DAY     = 0x000C,
        TIME_DIFFERENCE = 0x000D,

        REAL32          = 0x0008,
        REAL64          = 0x0011,

        INTEGER8        = 0x0002,
        INTEGER16       = 0x0003,
        INTEGER24       = 0x0010,
        INTEGER32       = 0x0004,
        INTEGER40       = 0x0012,
        INTEGER48       = 0x0013,
        INTEGER56       = 0x0014,
        INTEGER64       = 0x0015,

        UNSIGNED8       = 0x0005,
        UNSIGNED16      = 0x0006,
        UNSIGNED24      = 0x0016,
        UNSIGNED32      = 0x0007,
        UNSIGNED40      = 0x0018,
        UNSIGNED48      = 0x0019,
        UNSIGNED56      = 0x001A,
        UNSIGNED64      = 0x001B,

        GUID            = 0x001D,

        VISIBLE_STRING  = 0x0009,   // STRING(n)
        OCTET_STRING    = 0x000A,   // ARRAY [0..n] OF BYTE
        UNICODE_STRING  = 0x000B,   // ARRAY [0..n] OF UINT
        ARRAY_OF_INT    = 0x0260,   // ARRAY [0..n] OF INT
        ARRAY_OF_SINT   = 0x0261,   // ARRAY [0..n] OF SINT
        ARRAY_OF_DINT   = 0x0262,   // ARRAY [0..n] OF DINT
        ARRAY_OF_UDINT  = 0x0263,   // ARRAY [0..n] OF UDINT

        PDO_MAPPING     = 0x0021,
        SDO_PARAMETER   = 0x0022,
        IDENTITY        = 0x0023,

        COMMAND_PAR            = 0x0025,
        PDO_PARAMETER          = 0x0027,
        ENUM                   = 0x0028,
        SM_SYNCHRONISATION     = 0x0029,
        RECORD                 = 0x002A,
        BACKUP_PARAMETER       = 0x002B,
        MODULAR_DEVICE_PROFILE = 0x002C,
        ERROR_SETTING          = 0x0281,
        DIAGNOSIS_HISTORY      = 0x0282,
        EXTERNAL_SYNC_STATUS   = 0x0283,
        EXTERNAL_SYNC_SETTINGS = 0x0284,
        DEFTYPE_FSOEFRAME      = 0x0285,
        DEFTYPE_FSOECOMMPAR    = 0x0286
    };
    char const* toString(enum DataType type);

    // ETG.1020 base data type label as ESI and ENI files write it (e.g. "UINT", "BOOL"); ENOENT when unknown.
    result<DataType> dataTypeFromLabel(std::string_view label);

    // Wire properties of a basic CoE data type, for code that interprets raw entry
    // bytes (the name is already available via toString). size 0 = string.
    struct DataTypeInfo
    {
        DataType type;
        uint16_t size;       // fixed size in bytes; 0 for variable-length strings
        bool     is_signed;
        bool     is_real;
        bool     is_string;
    };

    // The fixed-width scalar + string data types, in a stable order.
    constexpr std::array<DataTypeInfo, 11> BASIC_DATA_TYPES = {{
        {DataType::UNSIGNED8,      1, false, false, false},
        {DataType::UNSIGNED16,     2, false, false, false},
        {DataType::UNSIGNED32,     4, false, false, false},
        {DataType::UNSIGNED64,     8, false, false, false},
        {DataType::INTEGER8,       1, true,  false, false},
        {DataType::INTEGER16,      2, true,  false, false},
        {DataType::INTEGER32,      4, true,  false, false},
        {DataType::INTEGER64,      8, true,  false, false},
        {DataType::REAL32,         4, false, true,  false},
        {DataType::REAL64,         8, false, true,  false},
        {DataType::VISIBLE_STRING, 0, false, false, true },
    }};


    constexpr bool isBasic(DataType type)
    {
        switch (type)
        {
            case DataType::BOOLEAN:
            case DataType::BYTE:
            case DataType::WORD:
            case DataType::DWORD:
            case DataType::BIT2:
            case DataType::BIT3:
            case DataType::BIT4:
            case DataType::BIT5:
            case DataType::BIT6:
            case DataType::BIT7:
            case DataType::BIT8:
            case DataType::INTEGER8:
            case DataType::INTEGER16:
            case DataType::INTEGER24:
            case DataType::INTEGER32:
            case DataType::INTEGER40:
            case DataType::INTEGER48:
            case DataType::INTEGER56:
            case DataType::INTEGER64:
            case DataType::UNSIGNED8:
            case DataType::UNSIGNED16:
            case DataType::UNSIGNED24:
            case DataType::UNSIGNED32:
            case DataType::UNSIGNED40:
            case DataType::UNSIGNED48:
            case DataType::UNSIGNED56:
            case DataType::UNSIGNED64:
            case DataType::REAL32:
            case DataType::REAL64:
            case DataType::VISIBLE_STRING:
            {
                return true;
            }
            default:
            {
                return false;
            }
        }
    }

    /// ETG1004 extension unit_specification
    /// For the textual description of the unit entry, the entry description shall be a definition in the object area
    /// 0x0400 … 0x04FF. The entry description itself is defined as a record of the UNIT type (0x2A) which is
    /// read-only in the object dictionary.
    constexpr uint32_t UNIT_OFFSET = 0x0400;
    struct UnitType
    {
        uint8_t reserved;
        uint8_t denominator;
        uint8_t numerator;
        int8_t prefix;
    };

    // ETG1000.5 Chapter 6.1.4.2.1 Formal model
    // ETG1000.6 Chapter 5.6.3.6.2 Get Entry Description Response
    namespace Access
    {
        constexpr uint16_t READ_PREOP   = (1 << 0);
        constexpr uint16_t READ_SAFEOP  = (1 << 1);
        constexpr uint16_t READ_OP      = (1 << 2);
        constexpr uint16_t WRITE_PREOP  = (1 << 3);
        constexpr uint16_t WRITE_SAFEOP = (1 << 4);
        constexpr uint16_t WRITE_OP     = (1 << 5);
        constexpr uint16_t RxPDO        = (1 << 6);
        constexpr uint16_t TxPDO        = (1 << 7);
        constexpr uint16_t BACKUP       = (1 << 8);
        constexpr uint16_t SETTING      = (1 << 9);

        // helpers
        constexpr uint16_t READ     = (Access::READ_PREOP  | Access::READ_SAFEOP  | Access::READ_OP);
        constexpr uint16_t WRITE    = (Access::WRITE_PREOP | Access::WRITE_SAFEOP | Access::WRITE_OP);
        constexpr uint16_t MAPPABLE = (Access::RxPDO | Access::TxPDO);
        constexpr uint16_t ALL      = 0x03ff;

        std::string toString(uint16_t access);
    }

    struct Entry    // ETG1000.5 6.1.4.2.1 Formal model
    {
        Entry() = default;
        Entry(uint8_t subindex, uint16_t bitlen, uint16_t bitoff,
             uint16_t access, DataType type, std::string const& description);
        ~Entry();

        Entry(Entry const&) = delete;
        Entry& operator=(Entry const& other) = delete;

        Entry(Entry&& other);
        Entry& operator=(Entry&& other);

        uint8_t      subindex;
        uint16_t     bitlen;    // For PDO, shall be < 11888
        uint16_t     bitoff;    // offset in bit
        uint16_t     access{0};
        DataType     type;
        // default value
        // min value
        // max value
        std::string  description;

        void* data{nullptr};
        // Internal ownership flag: true once PDO mapping redirects `data` into the
        // process image (dtor must not free it). Set only on the data object a PDO
        // maps; NOT a per-field "ready" API and never set on a 0x16xx/0x1Axx mapping object.
        bool is_mapped{false};

        /// Called before access
        std::vector<std::function<void(uint16_t access, Entry*)>> before_access;

        // Called after access
        std::vector<std::function<void(uint16_t access, Entry*)>> after_access;

        std::string dataToString() const;
    };
    std::string toString(Entry const& entry);

    struct Object   // ETG1000.5 6.1.4.2.1 Formal model
    {
        uint16_t            index = 0;
        ObjectCode          code  = ObjectCode::NIL;
        std::string         name;
        std::vector<Entry>  entries;
    };
    std::string toString(Object const& object);

    using Dictionary = std::vector<Object>;
    std::tuple<Object*, Entry*> findObject(Dictionary& dict, uint16_t index, uint8_t subindex);

    /// \brief Static well-formedness check for a dictionary that will be served by the SDO server.
    ///        Reports every entry that would trigger undefined behaviour when accessed over SDO:
    ///        an SDO-accessible entry with no backing storage, or an ARRAY/RECORD whose subindex 0
    ///        (entry count) is missing. Intended for tooling/tests/host startup - NOT for the slave
    ///        cyclic path. An empty result means the dictionary is safe to serve.
    std::vector<std::string> validateDictionary(Dictionary const& dict);

    /// \brief Give every SDO-accessible entry (access != 0, bitlen > 0) zero-initialized backing
    ///        storage if it has none. Backing storage is a structural requirement, distinct from an
    ///        ESI <DefaultData>/<DefaultValue> (which, when present, has already filled it). Additive:
    ///        entries that already own storage are left untouched, and missing entries are not
    ///        fabricated - only existing entries gain storage.
    void materializeStorage(Dictionary& dict);

    template<typename T>
    void addEntry(Object &object, uint8_t subindex, uint16_t bitlen, uint16_t bitoff,
                  uint16_t access, DataType type, std::string const& description, T data)
    {
        object.entries.emplace_back(subindex, bitlen, bitoff, access, type, description);
        auto& alloc = object.entries.back().data;
        std::size_t size = (bitlen + 7) / 8;  // sub-byte entries (BOOL/bitN) still need 1 byte
        if (size == 0)
        {
            size = 1;
        }
        alloc = std::malloc(size);

        if constexpr(std::is_same_v<const char*, T>)
        {
            std::memcpy(alloc, data, size);
        }
        else
        {
            std::memcpy(alloc, &data, size);
        }

    }

    inline void addEntry(Object &object, uint8_t subindex, uint16_t bitlen, uint16_t bitoff,
                         uint16_t access, DataType type, std::string const& description, std::nullptr_t)
    {
        object.entries.emplace_back(subindex, bitlen, bitoff, access, type, description);
    }

    Dictionary createOD();
    Dictionary& dictionary();
}

#endif

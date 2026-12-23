#include "kickcat/simulation/SimulatedSlave.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <numeric>
#include <optional>
#include <stdexcept>

#include <nlohmann/json.hpp>

#include "kickcat/CoE/OD.h"
#include "kickcat/ESC/EmulatedESC.h"
#include "kickcat/FoE/mailbox/response.h"
#include "kickcat/ESI/Parser.h"
#include "kickcat/ESI/SIIBuilder.h"
#include "kickcat/OS/Filesystem.h"
#include "kickcat/SIIParser.h"
#include "kickcat/simulation/DirectoryStorage.h"

namespace kickcat::sim
{
    using json = nlohmann::json;

    std::size_t storageSize(CoE::Entry const& entry)
    {
        return std::max<std::size_t>(1, (entry.bitlen + 7) / 8);
    }

    void saveDefaults(SimulatedSlave& sim)
    {
        for (auto const& object : *sim.dictionary)
        {
            for (auto const& entry : object.entries)
            {
                if (entry.data != nullptr)
                {
                    uint8_t const* data = static_cast<uint8_t const*>(entry.data);
                    sim.od_defaults.insert(sim.od_defaults.end(), data, data + storageSize(entry));
                }
            }
        }
    }

    void restoreDefaults(SimulatedSlave& sim)
    {
        uint8_t const* value = sim.od_defaults.data();
        for (auto& object : *sim.dictionary)
        {
            for (auto& entry : object.entries)
            {
                if (entry.data == nullptr)
                {
                    continue;
                }
                std::size_t const size = storageSize(entry);
                if (entry.is_mapped)
                {
                    entry.data      = std::calloc(1, size);  // was in the process image
                    entry.is_mapped = false;
                }
                std::memcpy(entry.data, value, size);
                value += size;
            }
        }
    }

    void resetSlave(SimulatedSlave& sim)
    {
        sim.esc->powerOnReset();
        sim.slave->start();
        std::iota(sim.input.begin(), sim.input.end(), 0);
        std::fill(sim.output.begin(), sim.output.end(), 0xFF);
        if (sim.dictionary)
        {
            restoreDefaults(sim);
        }
    }

    void ensureMailbox(SimulatedSlave& sim)
    {
        if (sim.mailbox)
        {
            return;
        }

        // Two slots: an SDO request may arrive while an FoE transfer holds the first one.
        sim.mailbox = std::make_unique<mailbox::response::Mailbox>(sim.esc.get(), 1024, 2);
        sim.slave->setMailbox(sim.mailbox.get());
    }

    void configureFoE(SimulatedSlave& sim, json const& config, std::string const& config_dir,
                      std::vector<uint8_t> const& eeprom_image)
    {
        if (not config.contains("foe_dir"))
        {
            return;
        }

        eeprom::SII sii;
        sii.parse(eeprom_image);
        if (not (sii.info.mailbox_protocol & eeprom::MailboxProtocol::FoE))
        {
            throw std::runtime_error("foe_dir is set but the device SII does not advertise FoE");
        }

        DirectoryStorage::Config foe_config;
        foe_config.directory = filesystem::join(config_dir, config["foe_dir"].get<std::string>());
        foe_config.password  = config.value("foe_password",  foe_config.password);
        foe_config.max_size  = config.value("foe_max_size",  foe_config.max_size);
        foe_config.read_only = config.value("foe_read_only", foe_config.read_only);
        if (not filesystem::isDirectory(foe_config.directory))
        {
            throw std::runtime_error("FoE directory not found: " + foe_config.directory);
        }

        sim.foe = std::make_unique<DirectoryStorage>(std::move(foe_config));
        ensureMailbox(sim);
        sim.mailbox->enableFoE(*sim.foe);

        uint16_t boot_size = std::max(sii.info.bootstrap_recv_mbx_size, sii.info.bootstrap_send_mbx_size);
        if ((sii.info.bootstrap_recv_mbx_size != 0) and (sii.info.bootstrap_send_mbx_size != 0))
        {
            // Same storage as the standard mailbox: each transfer keeps its own state
            sim.boot_mailbox = std::make_unique<mailbox::response::Mailbox>(
                sim.esc.get(), std::max<uint16_t>(1024, boot_size), 1);
            sim.boot_mailbox->enableFoE(*sim.foe);
            sim.slave->setBootstrapMailbox(sim.boot_mailbox.get());
        }
    }

    void configureDeviceDictionary(SimulatedSlave& sim, ESI::Device& device)
    {
        if (not device.dictionary.empty())
        {
            sim.dictionary = std::make_unique<CoE::Dictionary>(std::move(device.dictionary));
            sim.slave->setDictionary(sim.dictionary.get());
            saveDefaults(sim);

            // A mailboxless terminal (e.g. a digital I/O like EL1004) still gets its OD,
            // but only a device that declares a CoE mailbox is reachable by SDO.
            const bool esi_coe_advertised = (device.mailbox and device.mailbox->coe);
            if (esi_coe_advertised)
            {
                ensureMailbox(sim);
                sim.mailbox->enableCoE(*sim.dictionary);
            }
        }
    }

    // ESC port descriptor (0x0007) from an ESI Physics string: 2 bits per port,
    // 3 = MII (Y/H), 2 = EBUS (K), 0 = not implemented.
    uint8_t portDescriptor(std::string const& physics)
    {
        uint8_t desc = 0;
        std::size_t ports = std::min<std::size_t>(physics.size(), 4);
        for (std::size_t i = 0; i < ports; ++i)
        {
            uint8_t code = 0;
            if ((physics[i] == 'Y') or (physics[i] == 'H'))
            {
                code = 3;
            }
            else if (physics[i] == 'K')
            {
                code = 2;
            }
            desc = static_cast<uint8_t>(desc | (code << (2 * i)));
        }
        return desc;
    }

    SimulatedSlave buildSlave(std::string const& config_path)
    {
        std::string config_dir = filesystem::parent(config_path);

        result<std::vector<uint8_t>> raw_config = filesystem::readFile(config_path);
        if (not raw_config)
        {
            throw std::runtime_error("Failed to open config file: " + config_path + ": " + raw_config.error().message());
        }

        json config;
        try
        {
            config = json::parse(*raw_config);
        }
        catch (const json::parse_error& e)
        {
            throw std::runtime_error("Failed to parse JSON in " + config_path + ": " + e.what());
        }

        SimulatedSlave sim;
        sim.esc = std::make_unique<EmulatedESC>();
        sim.pdo   = std::make_unique<PDO>(sim.esc.get());
        sim.slave = std::make_unique<slave::Slave>(sim.esc.get(), sim.pdo.get());
        sim.esc->setDcAlwaysLocked(config.value("dc_always_locked", false));

        std::vector<uint8_t> eeprom_image;
        if (config.contains("esi"))
        {
            // Build the EEPROM image (and CoE dictionary) from a selected ESI device.
            std::string esi_full_path = filesystem::join(config_dir, config["esi"].get<std::string>());
            if (not filesystem::exists(esi_full_path))
            {
                throw std::runtime_error("ESI file not found: " + esi_full_path);
            }
            ESI::DeviceFilter filter;
            if (config.contains("device_type"))  { filter.type         = config["device_type"].get<std::string>(); }
            if (config.contains("product_code")) { filter.product_code = config["product_code"].get<uint32_t>();    }
            if (config.contains("revision_no"))  { filter.revision_no  = config["revision_no"].get<uint32_t>();     }

            try
            {
                ESI::Parser parser;
                ESI::Device device = parser.loadDevice(esi_full_path, filter);
                CoE::materializeStorage(device.dictionary);
                ESI::SIIOptions sii_options;
                sii_options.order_code_first = config.value("sii_order_code_first", false);
                eeprom_image = ESI::buildEepromImage(device, sii_options);
                sim.esc->loadEeprom(eeprom_image);
                if (not device.physics.empty())
                {
                    sim.esc->setPortDescriptor(portDescriptor(device.physics));
                }
                configureDeviceDictionary(sim, device);
            }
            catch (std::exception const& e)
            {
                throw std::runtime_error("Failed to build EEPROM from ESI " + esi_full_path + ": " + e.what());
            }
        }
        else if (config.contains("eeprom"))
        {
            std::string eeprom_full_path = filesystem::join(config_dir, config["eeprom"].get<std::string>());
            if (not filesystem::exists(eeprom_full_path))
            {
                throw std::runtime_error("EEPROM file not found: " + eeprom_full_path);
            }
            result<std::vector<uint8_t>> eeprom_file = filesystem::readFile(eeprom_full_path);
            if (not eeprom_file)
            {
                throw std::runtime_error("Failed to read EEPROM file: " + eeprom_full_path + ": " + eeprom_file.error().message());
            }
            eeprom_image = std::move(*eeprom_file);
            sim.esc->loadEeprom(eeprom_image);

            if (config.contains("coe_xml"))
            {
                std::string coe_xml_full_path = filesystem::join(config_dir, config["coe_xml"].get<std::string>());
                if (not filesystem::exists(coe_xml_full_path))
                {
                    throw std::runtime_error("CoE XML file not found: " + coe_xml_full_path);
                }
                eeprom::SII sii;
                sii.parse(eeprom_image);
                uint32_t revision_no = sii.info.revision_number;
                uint32_t product_code = sii.info.product_code;

                ESI::DeviceFilter filter;
                filter.revision_no = revision_no;
                filter.product_code = product_code;
                ESI::Parser parser;
                ESI::Device device = parser.loadDevice(coe_xml_full_path, filter);
                CoE::materializeStorage(device.dictionary);
                configureDeviceDictionary(sim, device);
            }
        }
        else
        {
            throw std::runtime_error("Config file " + config_path + " missing 'eeprom' or 'esi' field");
        }

        if (config.contains("station_alias"))
        {
            sim.esc->setStationAlias(config["station_alias"].get<uint16_t>());
        }

        configureFoE(sim, config, config_dir, eeprom_image);

        sim.input.resize(PDO_MAX_SIZE);
        std::iota(sim.input.begin(), sim.input.end(), 0);
        sim.output.assign(PDO_MAX_SIZE, 0xFF);
        sim.pdo->setInput(sim.input.data(), PDO_MAX_SIZE);
        sim.pdo->setOutput(sim.output.data(), PDO_MAX_SIZE);

        // Optional device behaviour (e.g. a CiA-402 motor plant), selected by the
        // config -- the factory is the only place that names a concrete device.
        sim.device = makeDeviceApp(*sim.slave, config);

        return sim;
    }
}

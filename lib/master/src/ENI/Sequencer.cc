#include <cstring>
#include <stdexcept>
#include <string>
#include <system_error>

#include "kickcat/ENI/Sequencer.h"
#include "kickcat/debug.h"
#include "kickcat/string_conversion.h"

namespace kickcat::ENI
{
    namespace
    {
        bool isAlControlWrite(InitCmd const& cmd, State target)
        {
            bool is_write = (cmd.cmd == Command::APWR) or (cmd.cmd == Command::FPWR) or (cmd.cmd == Command::BWR);
            uint16_t ado = std::get<1>(extractAddress(cmd.address));
            if (not is_write or (ado != reg::AL_CONTROL) or cmd.data.empty())
            {
                return false;
            }
            return (cmd.data[0] & State::MASK_STATE) == target;
        }

        State nextStateUp(State current)
        {
            switch (current)
            {
                case State::INIT:    { return State::PRE_OP;      }
                case State::PRE_OP:  { return State::SAFE_OP;     }
                case State::SAFE_OP: { return State::OPERATIONAL; }
                default:             { return State::INVALID;     }
            }
        }

        bool isRequestable(State state)
        {
            return (state == State::INIT) or (state == State::PRE_OP) or (state == State::SAFE_OP) or (state == State::OPERATIONAL);
        }

        std::runtime_error slaveError(std::string const& name, std::string const& what)
        {
            return std::runtime_error("ENI: " + name + ": " + what);
        }

        std::system_error refusal(Error code, std::string const& name, std::string const& what)
        {
            return std::system_error(code, "ENI: " + name + ": " + what);
        }

        result<uint16_t> readAlStatusCode(AbstractLink& link, InitCmd const& cmd)
        {
            auto [adp, ado] = extractAddress(cmd.address);
            if ((ado != reg::AL_STATUS) or ((cmd.cmd != Command::APRD) and (cmd.cmd != Command::FPRD)))
            {
                return unexpected{std::make_error_code(std::errc::invalid_argument)};
            }

            uint16_t code = 0;
            bool received = false;
            auto process = [&](DatagramHeader const*, uint8_t const* data, uint16_t wkc)
            {
                if (wkc != 1)
                {
                    return DatagramState::INVALID_WKC;
                }
                std::memcpy(&code, data, sizeof(code));
                received = true;
                return DatagramState::OK;
            };
            auto error = [](DatagramState const&) {};
            link.addDatagram(cmd.cmd, createAddress(adp, reg::AL_STATUS_CODE), code, process, error);
            link.processDatagrams();
            if (not received)
            {
                return unexpected{std::make_error_code(std::errc::io_error)};
            }
            return code;
        }
    }


    Sequencer::Sequencer(Bus& bus, std::shared_ptr<AbstractLink> link, Config const& config)
        : bus_(bus)
        , link_(std::move(link))
        , config_(config)
    {
    }


    result<Sequencer> Sequencer::create(Bus& bus, std::shared_ptr<AbstractLink> link, Config const& config)
    {
        Sequencer sequencer(bus, std::move(link), config);

        std::size_t const count = config.slaves.size();
        sequencer.eni_of_position_.assign(count, count);
        sequencer.position_of_eni_.assign(count, count);
        for (std::size_t i = 0; i < count; ++i)
        {
            ENI::SlaveInfo const& info = config.slaves[i].info;
            if (not info.phys_addr)
            {
                eni_error("ENI: %s: no PhysAddr\n", info.name.c_str());
                return unexpected{make_error_code(Error::missing_phys_addr)};
            }

            std::size_t position = i;
            if (info.auto_inc_addr)
            {
                position = static_cast<uint16_t>(0 - *info.auto_inc_addr);
            }
            if ((position >= count) or (sequencer.eni_of_position_[position] != count))
            {
                eni_error("ENI: %s: AutoIncAddr does not match a unique bus position\n", info.name.c_str());
                return unexpected{make_error_code(Error::invalid_position)};
            }
            sequencer.eni_of_position_[position] = i;
            sequencer.position_of_eni_[i] = position;
        }

        for (auto const& slave : config.slaves)
        {
            if (not slave.mailbox)
            {
                continue;
            }
            for (auto const& cmd : slave.mailbox->coe_init_cmds)
            {
                if ((cmd.ccs != 1) and (cmd.ccs != 2))
                {
                    eni_error("ENI: %s: '%s' has an unsupported Ccs %u\n", slave.info.name.c_str(), cmd.comment.c_str(), cmd.ccs);
                    return unexpected{make_error_code(Error::unsupported)};
                }
                if ((cmd.ccs == 2) and cmd.data.empty())
                {
                    eni_error("ENI: %s: '%s' uploads without Data to size its buffer\n", slave.info.name.c_str(), cmd.comment.c_str());
                    return unexpected{make_error_code(Error::unsupported)};
                }
            }
        }

        return sequencer;
    }


    ENI::Slave const& Sequencer::slaveAt(std::size_t position) const
    {
        return config_.slaves.at(eni_of_position_.at(position));
    }


    void Sequencer::requestState(State target, std::function<void()> const& background)
    {
        if (not isRequestable(target))
        {
            throw std::invalid_argument("ENI: only INIT, PRE_OP, SAFE_OP and OPERATIONAL can be requested");
        }
        if (not detected_)
        {
            detect();
        }

        if (target < state_)
        {
            transition(state_, target, background);
            return;
        }
        while (state_ < target)
        {
            transition(state_, nextStateUp(state_), background);
        }
    }


    void Sequencer::detect()
    {
        int32_t count = bus_.detectSlaves();
        if (static_cast<std::size_t>(count) != config_.slaves.size())
        {
            throw std::system_error(Error::slave_count_mismatch,
                "ENI: found " + std::to_string(count) + " slave(s), the ENI describes " + std::to_string(config_.slaves.size()));
        }
        detected_ = true;
    }


    void Sequencer::transition(State from, State to, std::function<void()> const& background)
    {
        result<transition::Type> found = transition::between(from, to);
        if (not found)
        {
            throw std::invalid_argument(std::string{"ENI: no transition from "} + toString(from) + " to " + toString(to));
        }
        transition::Type t = *found;
        bus_info("ENI transition %s\n", transition::toString(t));

        executeMaster(t, true, background);

        // Nothing device specific may reach a slave the ENI does not describe.
        if (t == transition::IP)
        {
            identifySlaves();
        }

        // IP CoE needs the mailbox, so it runs once PRE_OP is reached.
        std::vector<std::size_t> split(config_.slaves.size());
        for (std::size_t i = 0; i < config_.slaves.size(); ++i)
        {
            std::vector<InitCmd> const& cmds = config_.slaves[i].init_cmds;
            split[i] = cmds.size();
            for (std::size_t c = 0; c < cmds.size(); ++c)
            {
                if ((cmds[c].transitions & t) and isAlControlWrite(cmds[c], to))
                {
                    split[i] = c;
                    break;
                }
            }
        }
        executeSlaves(t, split, false, background);

        if (t == transition::IP)
        {
            attachMailboxes();
        }
        else
        {
            sendCoE(t, background);
        }

        executeSlaves(t, split, true, background);

        if (t == transition::IP)
        {
            sendCoE(t, background);
        }

        executeMaster(t, false, background);

        state_ = to;
    }


    void Sequencer::executeMaster(transition::Type t, bool before_slave, std::function<void()> const& background)
    {
        for (auto const& cmd : config_.master.init_cmds)
        {
            if ((cmd.transitions & t) and (cmd.before_slave == before_slave))
            {
                execute("master", cmd, background);
            }
        }
    }


    void Sequencer::executeSlaves(transition::Type t, std::vector<std::size_t> const& split, bool after_split,
                                  std::function<void()> const& background)
    {
        for (std::size_t i = 0; i < config_.slaves.size(); ++i)
        {
            std::vector<InitCmd> const& cmds = config_.slaves[i].init_cmds;
            std::size_t begin = 0;
            std::size_t end = split[i];
            if (after_split)
            {
                begin = split[i];
                end = cmds.size();
            }
            for (std::size_t c = begin; c < end; ++c)
            {
                if (cmds[c].transitions & t)
                {
                    execute(config_.slaves[i].info.name, cmds[c], background);
                }
            }
        }
    }


    void Sequencer::execute(std::string const& who, InitCmd const& cmd, std::function<void()> const& background)
    {
        // ETG.2100: Retries resends a failed command within its Timeout, a Validate polls within its own.
        nanoseconds timeout = cmd.timeout;
        if (cmd.validate)
        {
            timeout = cmd.validate->timeout;
        }
        nanoseconds start = now();
        int32_t attempts = cmd.retries + 1;
        while (true)
        {
            std::vector<uint8_t> reply(cmd.data.size());
            uint16_t wkc = 0;
            bool received = false;
            auto process = [&](DatagramHeader const*, uint8_t const* data, uint16_t answer_wkc)
            {
                std::memcpy(reply.data(), data, reply.size());
                wkc = answer_wkc;
                received = true;
                return DatagramState::OK;
            };
            auto error = [](DatagramState const&) {};

            link_->addDatagram(cmd.cmd, cmd.address, cmd.data.data(), static_cast<uint16_t>(cmd.data.size()), process, error);
            link_->processDatagrams();

            if (not received or (cmd.expected_wkc and (wkc != *cmd.expected_wkc)))
            {
                --attempts;
                if (attempts <= 0)
                {
                    throw slaveError(who, "'" + cmd.comment + "' failed (working counter " + std::to_string(wkc) + ")");
                }
                if ((timeout > 0ns) and (elapsed_time(start) > timeout))
                {
                    throw slaveError(who, "'" + cmd.comment + "' timed out (working counter " + std::to_string(wkc) + ")");
                }
                continue;
            }

            if (not cmd.validate or cmd.validate->matches(reply.data(), reply.size()))
            {
                return;
            }
            if (elapsed_time(start) > timeout)
            {
                std::string what = "'" + cmd.comment + "' validate timeout";
                result<uint16_t> al_status_code = readAlStatusCode(*link_, cmd);
                if (al_status_code)
                {
                    what += " (AL status code 0x" + toHex(*al_status_code) + ": " + ALStatus_to_string(*al_status_code) + ")";
                }
                throw slaveError(who, what);
            }
            background();
            sleep(1ms);
        }
    }


    void Sequencer::sendCoE(transition::Type t, std::function<void()> const& background)
    {
        for (std::size_t i = 0; i < config_.slaves.size(); ++i)
        {
            ENI::Slave const& eni = config_.slaves[i];
            if (not eni.mailbox)
            {
                continue;
            }
            kickcat::Slave& slave = bus_.slaves().at(position_of_eni_[i]);
            for (auto const& cmd : eni.mailbox->coe_init_cmds)
            {
                if (not (cmd.transitions & t) or cmd.disabled)
                {
                    continue;
                }

                nanoseconds timeout = cmd.timeout;
                if (timeout == 0ns)
                {
                    timeout = 1s;
                }
                Bus::Access access = Bus::Access::PARTIAL;
                if (cmd.complete_access)
                {
                    access = Bus::Access::COMPLETE;
                }

                try
                {
                    if (cmd.ccs == 1)
                    {
                        bus_.writeSDO(slave, cmd.index, cmd.subindex, access, cmd.data.data(), static_cast<uint32_t>(cmd.data.size()), timeout);
                    }
                    else
                    {
                        std::vector<uint8_t> buffer(cmd.data.size());
                        uint32_t size = static_cast<uint32_t>(buffer.size());
                        bus_.readSDO(slave, cmd.index, cmd.subindex, access, buffer.data(), &size, timeout);
                    }
                }
                catch (std::exception const& e)
                {
                    throw slaveError(eni.info.name, "'" + cmd.comment + "' on 0x" + toHex(cmd.index) + ":" + std::to_string(cmd.subindex) + ": " + e.what());
                }
                background();
            }
        }
    }


    void Sequencer::identifySlaves()
    {
        std::vector<kickcat::Slave>& slaves = bus_.slaves();
        for (std::size_t position = 0; position < slaves.size(); ++position)
        {
            slaves[position].address = *slaveAt(position).info.phys_addr;

            auto process = [](DatagramHeader const*, uint8_t const*, uint16_t wkc)
            {
                if (wkc != 1)
                {
                    return DatagramState::INVALID_WKC;
                }
                return DatagramState::OK;
            };
            auto error = [](DatagramState const& state)
            {
                THROW_ERROR_DATAGRAM("ENI: cannot set a station address", state);
            };
            uint16_t position_address = static_cast<uint16_t>(0 - position);
            link_->addDatagram(Command::APWR, createAddress(position_address, reg::STATION_ADDR), slaves[position].address, process, error);
        }
        link_->processDatagrams();

        // eeprom to master
        uint16_t const eeprom_config = 0;
        bus_.broadcastWrite(reg::EEPROM_CONFIG, &eeprom_config, sizeof(eeprom_config));
        bus_.fetchEeprom();
        bus_.fetchESC();
        bus_.fetchDL();
        checkIdentification();
        for (std::size_t position = 0; position < slaves.size(); ++position)
        {
            checkIdentity(position);
        }
    }


    void Sequencer::attachMailboxes()
    {
        std::vector<kickcat::Slave>& slaves = bus_.slaves();
        for (std::size_t position = 0; position < slaves.size(); ++position)
        {
            checkMailbox(position);
        }

        if (not handlers_attached_)
        {
            for (auto& slave : slaves)
            {
                bus_.addMailboxHandlers(slave);
            }
            handlers_attached_ = true;
        }
    }


    void Sequencer::checkIdentity(std::size_t position)
    {
        ENI::SlaveInfo const& eni = slaveAt(position).info;
        eeprom::InfoEntry const& sii = bus_.slaves()[position].sii.info;
        bool same = (sii.vendor_id == eni.vendor_id) and (sii.product_code == eni.product_code);
        if (eni.serial_no and (*eni.serial_no != 0))
        {
            same = same and (sii.serial_number == *eni.serial_no);
        }
        if (not same)
        {
            throw refusal(Error::identity_mismatch, eni.name, "identity differs from the SII (vendor 0x" + toHex(sii.vendor_id)
                + ", product 0x" + toHex(sii.product_code) + ")");
        }
    }


    void Sequencer::checkMailbox(std::size_t position)
    {
        ENI::Slave const& eni = slaveAt(position);
        kickcat::Slave& slave = bus_.slaves()[position];
        if (not eni.mailbox)
        {
            return;
        }
        if ((eni.mailbox->protocols & ~slave.sii.info.mailbox_protocol) != 0)
        {
            throw refusal(Error::mailbox_mismatch, eni.info.name, "mailbox protocols not supported by the SII");
        }

        SyncManager::Register sm[2];
        readRegister(*link_, slave.address, reg::SYNC_MANAGER, sm);
        bool enabled = (sm[0].activate & 1) and (sm[1].activate & 1) and (sm[0].length > 0) and (sm[1].length > 0);
        bool as_eni  = (sm[0].start_address == eni.mailbox->send.start) and (sm[0].length == eni.mailbox->send.length)
                   and (sm[1].start_address == eni.mailbox->recv.start) and (sm[1].length == eni.mailbox->recv.length);
        if (not enabled or not as_eni)
        {
            throw refusal(Error::mailbox_mismatch, eni.info.name, "SM0/SM1 do not hold the mailbox the ENI describes");
        }

        if ((sm[0].start_address != slave.mailbox.recv_offset) or (sm[0].length != slave.mailbox.recv_size)
            or (sm[1].start_address != slave.mailbox.send_offset) or (sm[1].length != slave.mailbox.send_size))
        {
            bus_info("ENI: %s: mailbox layout differs from the SII default\n", eni.info.name.c_str());
        }
        slave.mailbox.recv_offset = sm[0].start_address;
        slave.mailbox.recv_size   = sm[0].length;
        slave.mailbox.send_offset = sm[1].start_address;
        slave.mailbox.send_size   = sm[1].length;
    }


    void Sequencer::checkIdentification()
    {
        std::vector<kickcat::Slave>& slaves = bus_.slaves();
        for (std::size_t position = 0; position < slaves.size(); ++position)
        {
            ENI::SlaveInfo const& eni = slaveAt(position).info;
            if (not eni.identification)
            {
                continue;
            }

            uint16_t value = 0;
            readRegister(*link_, slaves[position].address, eni.identification->ado, value);
            if (value != eni.identification->value)
            {
                throw refusal(Error::identity_mismatch, eni.name, "explicit identification 0x" + toHex(value) + " differs from 0x" + toHex(eni.identification->value));
            }
        }
    }
}

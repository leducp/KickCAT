#include "MotorPanel.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>

#include "imgui.h"

#include "kickcat/CoE/CiA/DS402/Drive.h"
#include "kickcat/CoE/CiA/DS402/StateMachine.h"

#include "BusSession.h"
#include "BusProtocol.h"
#include "PdoLayout.h"
#include "Theme.h"

namespace kickcat::kickui
{
    namespace
    {
        namespace ctrl   = CoE::CiA::DS402::control;
        namespace status = CoE::CiA::DS402::status;

        std::array<Choice<int>, 3> const MODES{{
            {0, "CSP", "Cyclic synchronous position"},
            {1, "CSV", "Cyclic synchronous velocity"},
            {2, "CST", "Cyclic synchronous torque"},
        }};
        ctrl::ControlMode const MODE_VALUES[] = {ctrl::POSITION_CYCLIC,
                                                 ctrl::VELOCITY_CYCLIC,
                                                 ctrl::TORQUE_CYCLIC};
        char const* const PADDING_LABELS[] = {"Auto (dummy, widen on abort)",
                                              "Dummy entry (spec)",
                                              "Widen object (broad compat)"};
        CoE::CiA::DS402::Drive::PaddingStyle const PADDING_VALUES[] = {
            CoE::CiA::DS402::Drive::PaddingStyle::Auto,
            CoE::CiA::DS402::Drive::PaddingStyle::DummyEntry,
            CoE::CiA::DS402::Drive::PaddingStyle::WidenObject};
        std::array<Choice<int>, 3> const SOURCES{{
            {0, "Manual",    "Ramp to a target"},
            {1, "Jog",       "Move while a button is held"},
            {2, "Generator", "Follow a waveform"},
        }};
        std::array<Choice<int>, 3> const WAVES{{
            {0, "Sine"},
            {1, "Step"},
            {2, "Triangle"},
        }};

        // The curve: 10 s at 50 Hz.
        constexpr double      SAMPLE_PERIOD_S = 0.02;
        constexpr std::size_t SAMPLES         = 500;

        struct Quantity
        {
            char const* name;
            char const* unit;
            char const* ramp_unit;
        };

        Quantity quantity(int mode_index)
        {
            if (mode_index == 1)
            {
                return {"Velocity", "rad/s", "rad/s^2"};
            }
            if (mode_index == 2)
            {
                return {"Torque", "Nm", "Nm/s"};
            }
            return {"Position", "rad", "rad/s"};
        }

        char const* driveState(DriveFeedback const& fb)
        {
            if (fb.faulted)
            {
                return "Fault";
            }
            if (fb.status_word & status::masks::OPERATION_ENABLE)
            {
                return "Operation enabled";
            }
            if (fb.status_word & status::masks::SWITCHED_ON)
            {
                return "Switched on";
            }
            if (fb.status_word & status::masks::READY_TO_SWITCH_ON)
            {
                return "Ready to switch on";
            }
            return "Switch on disabled";
        }

        // A labelled number with its unit. True once the edit is complete.
        bool numberRow(char const* label, float& value, char const* unit)
        {
            row(label);
            ImGui::PushID(label);
            ImGui::SetNextItemWidth(px(84.0f));
            ImGui::InputFloat("##value", &value);
            bool const done = ImGui::IsItemDeactivatedAfterEdit();
            ImGui::PopID();
            if (unit != nullptr)
            {
                ImGui::SameLine();
                muted(unit);
            }
            return done;
        }

        void rightAligned(char const* text)
        {
            alignRight(ImGui::CalcTextSize(text).x);
            ImGui::TextUnformatted(text);
        }

        constexpr char const* CYCLING_REASON = "The mapping is fixed while the bus cycles. Set the bus to PRE-OP to change it.";
    }

    bool MotorPanel::appliesTo(Device const& device) const
    {
        return device.isMotor();
    }

    float MotorPanel::safeManualTarget(DriveFeedback const& fb) const
    {
        if (mode_index_ == 0)  // CSP: hold the current position
        {
            return static_cast<float>(fb.actual_pos);
        }
        return 0.0f;  // velocity / torque: a stop is zero, not the position value
    }

    bool MotorPanel::unitsValid() const
    {
        return (ticks_per_rev_ > 0.0f) and (gear_ratio_ > 0.0f) and (rated_torque_ > 0.0f);
    }

    bool MotorPanel::mappingValid() const
    {
        long const rx_pdo = std::strtol(rx_pdo_buf_, nullptr, 0);
        long const tx_pdo = std::strtol(tx_pdo_buf_, nullptr, 0);
        return (rx_pdo >= 0x1600) and (rx_pdo <= 0x17FF) and (tx_pdo >= 0x1A00) and (tx_pdo <= 0x1BFF);
    }

    OperateConfig MotorPanel::config() const
    {
        OperateConfig config;
        config.units.encoder_ticks_per_rev = ticks_per_rev_;
        config.units.gear_ratio            = gear_ratio_;
        config.units.rated_torque_Nm       = rated_torque_;
        config.mode       = MODE_VALUES[mode_index_];
        config.rx_pdo_map = static_cast<uint16_t>(std::strtol(rx_pdo_buf_, nullptr, 0));
        config.tx_pdo_map = static_cast<uint16_t>(std::strtol(tx_pdo_buf_, nullptr, 0));
        config.padding    = PADDING_VALUES[padding_index_];
        return config;
    }

    void MotorPanel::syncConfig(BusSession& session, Device& device)
    {
        if (not device.isConfigured())
        {
            loaded_ = false;
            return;
        }
        OperateConfig const stored = session.configOf(device.index);
        if (not loaded_)
        {
            for (int k = 0; k < IM_ARRAYSIZE(MODE_VALUES); ++k)
            {
                if (MODE_VALUES[k] == stored.mode)
                {
                    mode_index_ = k;
                }
            }
            for (int k = 0; k < IM_ARRAYSIZE(PADDING_VALUES); ++k)
            {
                if (PADDING_VALUES[k] == stored.padding)
                {
                    padding_index_ = k;
                }
            }
            ticks_per_rev_ = static_cast<float>(stored.units.encoder_ticks_per_rev);
            gear_ratio_    = static_cast<float>(stored.units.gear_ratio);
            rated_torque_  = static_cast<float>(stored.units.rated_torque_Nm);
            std::snprintf(rx_pdo_buf_, sizeof(rx_pdo_buf_), "0x%04X", stored.rx_pdo_map);
            std::snprintf(tx_pdo_buf_, sizeof(tx_pdo_buf_), "0x%04X", stored.tx_pdo_map);
            loaded_ = true;
            return;
        }
        if (session.isOperatingAny() or (not unitsValid()) or (not mappingValid()))
        {
            return;
        }
        OperateConfig const shown = config();
        bool const same = (shown.mode == stored.mode) and (shown.padding == stored.padding)
            and (shown.rx_pdo_map == stored.rx_pdo_map) and (shown.tx_pdo_map == stored.tx_pdo_map)
            and (shown.units.encoder_ticks_per_rev == stored.units.encoder_ticks_per_rev)
            and (shown.units.gear_ratio == stored.units.gear_ratio)
            and (shown.units.rated_torque_Nm == stored.units.rated_torque_Nm);
        if (not same)
        {
            device.configureSlave(shown);
        }
    }

    void MotorPanel::render(BusSession& session, Device& device)
    {
        syncConfig(session, device);

        // Feedback comes from the published snapshot: the UI never reaches into the RT thread's state.
        DriveFeedback fb;
        std::string error;
        auto snap = session.snapshot();
        if (snap and (device.index >= 0) and (device.index < static_cast<int>(snap->slaves.size())))
        {
            fb    = snap->slaves[device.index].fb;
            error = snap->slaves[device.index].motor_error;
        }

        // Null while the loop is stopped: the cards stay, their commands are greyed.
        std::shared_ptr<MotorControl> control;
        if (device.isOperating())
        {
            control = device.motor();
        }
        MotorControl* motor = control.get();
        if (motor == nullptr)
        {
            synced_ = false;
            fb.operational = false;
            fb.enabled     = false;
            fb.faulted     = false;
        }
        else
        {
            followOperational(motor, fb);
            sample(fb);
        }

        if (not error.empty())
        {
            beginBox(Tone::bad);
            ImGui::TextUnformatted(error.c_str());
            endBox();
        }

        float const gap   = px(14.0f);
        float const total = ImGui::GetContentRegionAvail().x;
        float left  = total;
        float right = total;
        bool const side_by_side = total >= px(740.0f);
        if (side_by_side)
        {
            left  = (total - gap) * 0.47f;
            right = total - gap - left;
        }
        column_ = left;
        ImGui::BeginGroup();
        driveCard(session, device, motor, fb);
        modeCard(motor, fb);
        setpointCard(motor, fb);
        layoutCard(session, device);
        mappingCard(session);
        unitsCard(motor, fb);
        ImGui::EndGroup();
        if (side_by_side)
        {
            ImGui::SameLine(0.0f, gap);
        }
        column_ = right;
        ImGui::BeginGroup();
        chartCard();
        feedbackCard(fb, motor != nullptr);
        ImGui::EndGroup();
    }

    void MotorPanel::followOperational(MotorControl* motor, DriveFeedback const& fb)
    {
        if (fb.operational == synced_)
        {
            return;
        }
        // Entering or leaving OP: neither the generator nor the jog may go on.
        synced_      = fb.operational;
        gen_running_ = false;
        hold(motor, fb, SetpointSource::Manual);
    }

    void MotorPanel::hold(MotorControl* motor, DriveFeedback const& fb, SetpointSource source)
    {
        manual_target_ = safeManualTarget(fb);
        motor->edit([&](MotorControl::Command& c)
        {
            c.mode     = static_cast<int>(MODE_VALUES[mode_index_]);
            c.source   = static_cast<int>(source);
            c.hold     = true;
            c.jog_rate = 0.0;
        });
    }

    bool MotorPanel::energized(MotorControl* motor, DriveFeedback const& fb) const
    {
        return fb.enabled or ((motor != nullptr) and motor->command().enable and (motor->command().enable_count != fb.canceled_enable));
    }

    void MotorPanel::driveCard(BusSession& session, Device const& device, MotorControl* motor, DriveFeedback const& fb)
    {
        beginCard("##drive", column_);
        muted("Drive");
        Tone tone = Tone::idle;
        if (fb.enabled)
        {
            tone = Tone::ok;
        }
        if (fb.faulted)
        {
            tone = Tone::bad;
        }
        dot(tone);
        ImGui::SameLine();
        ImGui::TextUnformatted(driveState(fb));
        char words[64];
        std::snprintf(words, sizeof(words), "sw 0x%04X  cw 0x%04X", fb.status_word, fb.control_word);
        ImGui::SameLine();
        alignRight(ImGui::CalcTextSize(words).x);
        muted(words);

        std::string why;
        if (not fb.operational)
        {
            why = std::string("Needs OP: this slave is in ") + stateLabel(session.slaveAlStatus(device.index)) + ". Set the bus to OP.";
        }
        else if (fb.faulted)
        {
            why = "The drive reports a fault: use Clear fault.";
        }
        if (energized(motor, fb))
        {
            if (button("Disable", Look::stop, nullptr, "De-energize the drive and drop its setpoint"))
            {
                source_index_ = 0;
                gen_running_  = false;
                motor->disable();
                hold(motor, fb, SetpointSource::Manual);
            }
        }
        else
        {
            char const* reason = nullptr;
            if (not why.empty())
            {
                reason = why.c_str();
            }
            if (button("Enable", Look::go, reason, "Energize the drive: it holds its actual position"))
            {
                motor->enable();
            }
        }
        ImGui::SameLine();
        char const* no_fault = "No fault to clear: the drive reports none.";
        if (fb.faulted)
        {
            no_fault = nullptr;
        }
        if (button("Clear fault", Look::plain, no_fault, "Clears the fault and enables the drive"))
        {
            motor->enable();  // DS402 acknowledges the fault during the enable sequence
        }
        if (fb.faulted)
        {
            char text[96];
            std::snprintf(text, sizeof(text), "The drive reports error 0x%04X and cut its power.", fb.error_code);
            beginBox(Tone::bad);
            ImGui::TextUnformatted(text);
            endBox();
        }
        else if (not why.empty())
        {
            note(why.c_str());
        }
        endCard();
    }

    void MotorPanel::modeCard(MotorControl* motor, DriveFeedback const& fb)
    {
        beginCard("##mode", column_);
        muted("Mode");
        if (segmented<int>("##modes", MODES, mode_index_))
        {
            // The curve and the amplitude are in the unit of the previous mode.
            target_history_.clear();
            actual_history_.clear();
            gen_running_ = false;
            if (motor != nullptr)
            {
                hold(motor, fb, SetpointSource::Manual);
            }
        }
        if (motor == nullptr)
        {
            note("Used at the next bring-up.");
        }
        endCard();
    }

    void MotorPanel::sendSource(MotorControl* motor, DriveFeedback const& fb, SetpointSource source)
    {
        if ((motor != nullptr) and (motor->command().source != static_cast<int>(source)))
        {
            hold(motor, fb, source);
        }
    }

    void MotorPanel::setpointCard(MotorControl* motor, DriveFeedback const& fb)
    {
        beginCard("##setpoint", column_);
        muted("Setpoint");
        bool const changed = segmented<int>("##sources", SOURCES, source_index_);
        if (not fb.operational)
        {
            motor = nullptr;
        }
        if (changed)
        {
            gen_running_ = false;
            if (motor != nullptr)
            {
                hold(motor, fb, SetpointSource::Manual);
            }
        }
        ImGui::BeginDisabled(motor == nullptr);
        if (source_index_ == 0)
        {
            manualSetpoint(motor, fb);
        }
        else if (source_index_ == 1)
        {
            jogSetpoint(motor, fb);
        }
        else
        {
            generatorSetpoint(motor, fb);
        }
        ImGui::EndDisabled();

        std::string driver = "Held at the actual position: the drive is disabled";
        Tone tone = Tone::idle;
        if (fb.enabled)
        {
            tone = Tone::busy;
            char text[96];
            Quantity const q = quantity(mode_index_);
            driver = "Jog: moves only while a button is held";
            if (source_index_ == 0)
            {
                std::snprintf(text, sizeof(text), "Manual: ramps to the target at %.2f %s", static_cast<double>(ramp_rate_), q.ramp_unit);
                driver = text;
            }
            if (source_index_ == 2)
            {
                driver = "Generator paused: holds the actual position";
                if (gen_running_)
                {
                    std::snprintf(text, sizeof(text), "Generator: %s, %.2f %s, %.2f Hz", WAVES[wave_index_].label,
                                  static_cast<double>(gen_amp_), q.unit, static_cast<double>(gen_freq_));
                    driver = text;
                }
            }
        }
        beginBox(tone);
        ImGui::TextUnformatted(driver.c_str());
        endBox();
        endCard();
    }

    void MotorPanel::manualSetpoint(MotorControl* motor, DriveFeedback const& fb)
    {
        sendSource(motor, fb, SetpointSource::Manual);
        Quantity const q = quantity(mode_index_);
        bool send = numberRow("Target", manual_target_, q.unit);
        ImGui::SameLine();
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() - px(4.0f));
        send |= smallButton("Send", Look::primary);
        ImGui::SameLine();
        if (smallButton("= actual", Look::plain, nullptr, "Set the target to the actual value"))
        {
            manual_target_ = static_cast<float>(actualValue(fb));
            send = true;
        }
        if (send and (motor != nullptr))
        {
            motor->setManualTarget(manual_target_);
        }
        numberRow("Ramp", ramp_rate_, q.ramp_unit);
        ImGui::SetItemTooltip("0 steps to the target at once");
        ramp_rate_ = std::max(ramp_rate_, 0.0f);
        if ((motor != nullptr) and (motor->command().manual_ramp != ramp_rate_))
        {
            motor->setManualRampRate(ramp_rate_);
        }
    }

    void MotorPanel::jogSetpoint(MotorControl* motor, DriveFeedback const& fb)
    {
        sendSource(motor, fb, SetpointSource::Jog);
        char const* label = "Speed";
        char const* unit  = "rad/s";
        char const* ramp  = "rad/s^2";
        if (mode_index_ == 2)
        {
            label = "Torque";
            unit  = "Nm";
            ramp  = "Nm/s";
        }
        numberRow(label, jog_rate_, unit);
        numberRow("Ramp", jog_accel_, ramp);
        jog_accel_ = std::max(jog_accel_, 0.0f);

        float const half = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) / 2.0f;
        ImGui::Button("-", ImVec2(half, 0.0f));
        ImGui::SetItemTooltip("Hold to jog");
        bool const minus = ImGui::IsItemActive();
        ImGui::SameLine();
        ImGui::Button("+", ImVec2(half, 0.0f));
        ImGui::SetItemTooltip("Hold to jog");
        bool const plus = ImGui::IsItemActive();

        float rate = 0.0f;
        if (plus)
        {
            rate = jog_rate_;
        }
        else if (minus)
        {
            rate = -jog_rate_;
        }
        if ((motor != nullptr) and ((rate != 0.0f) or (motor->command().jog_rate != rate) or (motor->command().jog_ramp != jog_accel_)))
        {
            motor->edit([&](MotorControl::Command& c)
            {
                c.jog_rate = rate;
                c.jog_ramp = jog_accel_;
                c.jog_at   = now();
            });
        }
    }

    void MotorPanel::generatorSetpoint(MotorControl* motor, DriveFeedback const& fb)
    {
        Quantity const q = quantity(mode_index_);
        row("Waveform");
        segmented<int>("##waves", WAVES, wave_index_);
        numberRow("Amplitude", gen_amp_, q.unit);
        numberRow("Frequency", gen_freq_, "Hz");
        if (mode_index_ == 0)
        {
            // Committed while running only: paused, the hold target must stand.
            if (numberRow("Center", manual_target_, q.unit) and gen_running_ and (motor != nullptr))
            {
                motor->setManualTarget(manual_target_);
            }
        }
        else
        {
            numberRow("Offset", gen_offset_, q.unit);
        }

        // It advances only while running and enabled: a pause or a disable holds the position.
        char const* label = "Start";
        if (gen_running_)
        {
            label = "Pause";
        }
        char const* reason = nullptr;
        if (not fb.enabled)
        {
            reason = "Enable the drive first";
            gen_running_ = false;
        }
        if (button(label, Look::go, reason))
        {
            gen_running_ = not gen_running_;
        }
        if (motor == nullptr)
        {
            return;
        }
        if (gen_running_)
        {
            MotorControl::Command const& sent = motor->command();
            int const source = static_cast<int>(SetpointSource::Generator);
            if ((sent.source != source) or (sent.gen_wave != wave_index_) or (sent.gen_amp != gen_amp_)
                or (sent.gen_freq != gen_freq_) or (sent.gen_offset != gen_offset_))
            {
                bool const starting = (sent.source != source);
                if (starting)
                {
                    manual_target_ = safeManualTarget(fb);
                }
                motor->edit([&](MotorControl::Command& c)
                {
                    c.source     = source;
                    c.hold       = c.hold or starting;
                    c.gen_wave   = wave_index_;
                    c.gen_amp    = gen_amp_;
                    c.gen_freq   = gen_freq_;
                    c.gen_offset = gen_offset_;
                });
            }
            return;
        }
        sendSource(motor, fb, SetpointSource::Manual);
    }

    void MotorPanel::layoutCard(BusSession& session, Device& device)
    {
        beginCard("##layout", column_);
        if (not fold("PDO layout"))
        {
            endCard();
            return;
        }
        PdoScan const scan = pdoLayout(session, device);
        PdoMapping const& mapping = scan.mapping;
        if ((not pdoLayoutMissing(session, device, scan)) and ImGui::BeginTable("##entries", 5, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_BordersInnerH))
        {
            ImGui::TableSetupColumn("Dir");
            ImGui::TableSetupColumn("Object");
            ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("Bit");
            ImGui::TableSetupColumn("Bits");
            ImGui::TableHeadersRow();
            auto rows = [&device](char const* direction, std::vector<PdoEntry> const& entries)
            {
                int bit = 0;
                for (PdoEntry const& e : entries)
                {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    muted(direction);
                    ImGui::TableNextColumn();
                    ImGui::Text("0x%04X:%02X", e.index, e.sub);
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(objectName(device, e.index, e.sub).c_str());
                    ImGui::TableNextColumn();
                    ImGui::Text("%d", bit);
                    ImGui::TableNextColumn();
                    ImGui::Text("%u", e.bits);
                    bit += e.bits;
                }
            };
            rows("Out", mapping.rx);
            rows("In", mapping.tx);
            ImGui::EndTable();
        }
        endCard();
    }

    void MotorPanel::mappingCard(BusSession& session)
    {
        beginCard("##mapping", column_);
        muted("Mapping");
        char const* reason = nullptr;
        if (session.isOperatingAny())
        {
            reason = CYCLING_REASON;
        }
        beginGreyed(reason);
        ImGui::BeginGroup();
        row("RxPDO");
        ImGui::SetNextItemWidth(px(100.0f));
        ImGui::InputText("##rx", rx_pdo_buf_, sizeof(rx_pdo_buf_));
        row("TxPDO");
        ImGui::SetNextItemWidth(px(100.0f));
        ImGui::InputText("##tx", tx_pdo_buf_, sizeof(tx_pdo_buf_));
        row("Mode padding");
        ImGui::Combo("##padding", &padding_index_, PADDING_LABELS, IM_ARRAYSIZE(PADDING_LABELS));
        ImGui::EndGroup();
        endGreyed(reason);
        if (reason == nullptr)
        {
            ImGui::SetItemTooltip("The mapping objects this drive uses: they depend on the drive.");
        }
        if (not mappingValid())
        {
            ImGui::TextColored(COLOR_RED, "RxPDO is 0x1600-0x17FF, TxPDO 0x1A00-0x1BFF.");
        }
        endCard();
    }

    void MotorPanel::unitsCard(MotorControl* motor, DriveFeedback const& fb)
    {
        beginCard("##units", column_);
        if (fold("Units") or (not unitsValid()))
        {
            char const* reason = nullptr;
            if (energized(motor, fb))
            {
                reason = "The setpoint would jump with its unit. Disable the drive to change it.";
            }
            beginGreyed(reason);
            ImGui::BeginGroup();
            bool changed = numberRow("Counts / rev", ticks_per_rev_, nullptr);
            changed |= numberRow("Gear ratio", gear_ratio_, nullptr);
            changed |= numberRow("Rated torque", rated_torque_, "Nm");
            ImGui::EndGroup();
            endGreyed(reason);
            if (not unitsValid())
            {
                ImGui::TextColored(COLOR_RED, "Units must be above 0.");
            }
            else if (changed and (motor != nullptr))
            {
                motor->setUnits(config().units);  // applied live by the RT thread
            }
        }
        endCard();
    }

    double MotorPanel::actualValue(DriveFeedback const& fb) const
    {
        if (mode_index_ == 1)
        {
            return fb.actual_vel;
        }
        if (mode_index_ == 2)
        {
            return fb.actual_torque;
        }
        return fb.actual_pos;
    }

    void MotorPanel::sample(DriveFeedback const& fb)
    {
        double const t = ImGui::GetTime();
        // Another tab breaks the curve: start again.
        if (t > next_sample_at_ + 0.5)
        {
            target_history_.clear();
            actual_history_.clear();
            next_sample_at_ = t;
        }
        while (t >= next_sample_at_)
        {
            next_sample_at_ += SAMPLE_PERIOD_S;
            target_history_.push_back(static_cast<float>(fb.target));
            actual_history_.push_back(static_cast<float>(actualValue(fb)));
        }
        for (std::vector<float>* history : {&target_history_, &actual_history_})
        {
            if (history->size() > SAMPLES)
            {
                history->erase(history->begin(), history->end() - SAMPLES);
            }
        }
    }

    void MotorPanel::chartCard()
    {
        beginCard("##chart", column_);
        Quantity const q = quantity(mode_index_);
        muted((std::string(q.name) + ", " + q.unit).c_str());
        float const width = ImGui::CalcTextSize("target").x + ImGui::CalcTextSize("actual").x + ImGui::CalcTextSize("last 10 s").x + px(56.0f);
        ImGui::SameLine();
        alignRight(width);
        legend("target", color::ACCENT);
        ImGui::SameLine();
        legend("actual", color::OK);
        ImGui::SameLine();
        muted("last 10 s");
        chart(px(180.0f), SAMPLES, {{color::ACCENT, target_history_}, {color::OK, actual_history_}});
        endCard();
    }

    void MotorPanel::feedbackCard(DriveFeedback const& fb, bool live)
    {
        beginCard("##feedback", column_);
        if (ImGui::BeginTable("##values", 3, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp))
        {
            ImGui::TableSetupColumn("Feedback", ImGuiTableColumnFlags_WidthStretch, 1.2f);
            ImGui::TableSetupColumn("Raw", ImGuiTableColumnFlags_WidthStretch, 1.0f);
            ImGui::TableSetupColumn("SI", ImGuiTableColumnFlags_WidthStretch, 1.0f);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            muted("Feedback");
            for (char const* title : {"Raw", "SI"})
            {
                ImGui::TableNextColumn();
                alignRight(ImGui::CalcTextSize(title).x);
                muted(title);
            }
            auto line = [live](char const* name, char const* raw, char const* si)
            {
                if (not live)
                {
                    raw = "-";
                    si  = "-";
                }
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(name);
                ImGui::PushFont(g_mono_font, 0.0f);
                ImGui::TableNextColumn();
                rightAligned(raw);
                ImGui::TableNextColumn();
                rightAligned(si);
                ImGui::PopFont();
            };
            char raw[48];
            char si[48];
            std::snprintf(raw, sizeof(raw), "%d cnt", fb.actual_pos_raw);
            std::snprintf(si, sizeof(si), "%.4f rad", fb.actual_pos);
            line("Position", raw, si);
            std::snprintf(raw, sizeof(raw), "%d cnt/s", fb.actual_vel_raw);
            std::snprintf(si, sizeof(si), "%.4f rad/s", fb.actual_vel);
            line("Velocity", raw, si);
            std::snprintf(raw, sizeof(raw), "%d /1000", fb.actual_torque_raw);
            std::snprintf(si, sizeof(si), "%.2f Nm", fb.actual_torque);
            line("Torque", raw, si);
            std::snprintf(raw, sizeof(raw), "0x%04X", fb.error_code);
            char const* fault = "none";
            if (fb.error_code != 0)
            {
                fault = "fault";
            }
            line("Error code", raw, fault);
            std::snprintf(raw, sizeof(raw), "%d", fb.mode_display);
            char const* mode = "";
            for (int k = 0; k < IM_ARRAYSIZE(MODE_VALUES); ++k)
            {
                if (static_cast<int>(MODE_VALUES[k]) == fb.mode_display)
                {
                    mode = MODES[k].label;
                }
            }
            line("Mode display", raw, mode);
            ImGui::EndTable();
        }
        endCard();
    }
}

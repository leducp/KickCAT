#ifndef KICKCAT_TOOLS_KICKUI_MOTOR_PANEL_H
#define KICKCAT_TOOLS_KICKUI_MOTOR_PANEL_H

#include <vector>

#include "Panel.h"

namespace kickcat::kickui
{
    enum class SetpointSource;
    struct DriveFeedback;
    struct OperateConfig;
    class MotorControl;

    // DS402 drive control: bring-up, state machine, jog/step, motion generator.
    class MotorPanel : public Panel
    {
    public:
        char const* title() const override { return "Motor"; }
        bool appliesTo(Device const& device) const override;
        void render(BusSession& session, Device& device) override;

    private:
        void driveCard(BusSession& session, Device const& device, MotorControl* motor, DriveFeedback const& fb);
        void modeCard(MotorControl* motor, DriveFeedback const& fb);
        void setpointCard(MotorControl* motor, DriveFeedback const& fb);
        void layoutCard(BusSession& session, Device& device);
        void mappingCard(BusSession& session);
        void unitsCard(MotorControl* motor, DriveFeedback const& fb);
        void chartCard();
        void feedbackCard(DriveFeedback const& fb, bool live);

        void manualSetpoint(MotorControl* motor, DriveFeedback const& fb);
        void jogSetpoint(MotorControl* motor, DriveFeedback const& fb);
        void generatorSetpoint(MotorControl* motor, DriveFeedback const& fb);
        void sendSource(MotorControl* motor, DriveFeedback const& fb, SetpointSource source);
        // The drive stays where it is until a new setpoint is given.
        void hold(MotorControl* motor, DriveFeedback const& fb, SetpointSource source);
        // Enabled, or on its way.
        bool energized(MotorControl* motor, DriveFeedback const& fb) const;

        // The stored config follows the fields while the loop is stopped, so the bring-up
        // always uses what is on screen.
        void syncConfig(BusSession& session, Device& device);
        bool unitsValid() const;
        bool mappingValid() const;
        OperateConfig config() const;

        // Hold the drive when it leaves OP, seed its setpoint when it is back.
        void followOperational(MotorControl* motor, DriveFeedback const& fb);
        double actualValue(DriveFeedback const& fb) const;
        void sample(DriveFeedback const& fb);

        // Safe Manual setpoint for the current mode: hold actual position in CSP,
        // zero (stop) in velocity/torque modes (different units per mode).
        float safeManualTarget(DriveFeedback const& fb) const;

        // Bring-up parameters (UnitConfig + initial mode).
        float ticks_per_rev_ = 524288.0f;
        float gear_ratio_    = 1.0f;
        float rated_torque_  = 1.0f;
        int   mode_index_    = 0;   // 0=CSP, 1=CSV, 2=CST
        int   padding_index_ = 0;   // 0=Auto, 1=Dummy entry, 2=Widen object
        char  rx_pdo_buf_[12] = "0x1600";
        char  tx_pdo_buf_[12] = "0x1A00";

        float column_ = 0.0f;       // width of the column being drawn
        bool  loaded_ = false;      // the fields were filled from the stored config

        // Target and actual value of the active mode, for the curve.
        std::vector<float> target_history_;
        std::vector<float> actual_history_;
        double next_sample_at_ = 0.0;

        // Setpoint controls.
        int   source_index_ = 0;    // 0=Manual, 1=Jog, 2=Generator
        float manual_target_ = 0.0f;
        float ramp_rate_     = 1.0f; // manual slew rate (unit/s); 0 = step
        float jog_rate_      = 1.0f;
        float jog_accel_     = 5.0f; // jog ramp (unit/s^2); 0 = step to rate
        int   wave_index_    = 0;    // 0=Sine, 1=Step, 2=Triangle
        float gen_amp_       = 0.5f;
        float gen_freq_      = 0.5f;
        float gen_offset_    = 0.0f;
        bool  gen_running_   = false; // generator play/pause (paused holds position)

        // True once the setpoint fields have been synced to the live position for
        // the current operation (cleared when the drive leaves OP).
        bool  synced_ = false;
    };
}

#endif

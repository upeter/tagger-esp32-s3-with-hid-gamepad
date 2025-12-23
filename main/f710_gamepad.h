#pragma once

#include <stdint.h>

// Logical state of the F710 gamepad, mapped to a PS4-like API.
// Axes are signed 16-bit values, buttons are booleans.
// Names combine PS4 and F710/XInput terminology where they differ
// (e.g. Triangle_Y, L1_LB, LStickX_LX).
struct F710State {
    int16_t lStickX = 0;
    int16_t lStickY = 0;
    int16_t rStickX = 0;
    int16_t rStickY = 0;

    bool left   = false;
    bool down   = false;
    bool right  = false;
    bool up     = false;

    bool square_X   = false;  // PS4 Square  <-> F710 X
    bool cross_A    = false;  // PS4 Cross   <-> F710 A
    bool circle_B   = false;  // PS4 Circle  <-> F710 B
    bool triangle_Y = false;  // PS4 Triangle<-> F710 Y

    bool l1_LB = false;       // PS4 L1 <-> F710 LB
    bool r1_RB = false;       // PS4 R1 <-> F710 RB
    bool l2_LT = false;       // PS4 L2 <-> F710 LT
    bool r2_RT = false;       // PS4 R2 <-> F710 RT

    bool share_Back    = false;  // PS4 Share   <-> F710 Back
    bool options_Start  = false;  // PS4 Options <-> F710 Start
    bool psButton_Mode  = false;  // PS button   <-> F710 Mode/Logitech button (if available)
    bool touchpad = false;  // Not present on F710, always false

    bool charging = false;  // Not available via HID, always false
    bool audio    = false;  // Not available, always false
    bool mic      = false;  // Not available, always false
    uint8_t battery = 0;    // Not available, always 0
};

// Notification callback invoked when a new HID report has been parsed
// and the F710State has been updated. The callback receives the
// current state so you can react directly to inputs.
typedef void (*F710NotifyCallback)(const F710State &state);

class F710Class {
public:
    // Attach a callback similar to PS4.notify(). Pass nullptr to detach.
    void attach(F710NotifyCallback cb);

    // Enable or disable verbose report logging from F710_handleReport.
    // By default this is disabled; enable it when you want to see
    // all decoded reports (sticks, buttons, raw bytes) in the log.
    void setVerboseReportLogging(bool enabled);

    // Accessors modelled after the PS4 API, but with more explicit types.
    // Stick values are normalized to the range [0, 255] (0 = full negative,
    // 128 = centre, 255 = full positive).
    // Combined PS4/F710 names:
    //   LStickX_LX:  PS4 LStickX  <-> F710 LX
    //   LStickY_LY:  PS4 LStickY  <-> F710 LY
    //   RStickX_RX:  PS4 RStickX  <-> F710 RX
    //   RStickY_RY:  PS4 RStickY  <-> F710 RY
    uint8_t LStickX_LX() const;
    uint8_t LStickY_LY() const;
    uint8_t RStickX_RX() const;
    uint8_t RStickY_RY() const;

    // D-pad (PS4-style names)
    bool Left() const;
    bool Down() const;
    bool Right() const;
    bool Up() const;

    // Face buttons (combined PS4/F710 names)
    //   Square_X   : PS4 Square   <-> F710 X
    //   Cross_A    : PS4 Cross    <-> F710 A
    //   Circle_B   : PS4 Circle   <-> F710 B
    //   Triangle_Y : PS4 Triangle <-> F710 Y
    bool Square_X() const;
    bool Cross_A() const;
    bool Circle_B() const;
    bool Triangle_Y() const;

    // Shoulder/trigger buttons (combined PS4/F710 names)
    //   L1_LB, R1_RB, L2_LT, R2_RT
    bool L1_LB() const;
    bool R1_RB() const;
    bool L2_LT() const;
    bool R2_RT() const;

    // System buttons (combined PS4/F710 names)
    //   Share_Back, Options_Start, PSButton_Mode
    bool Share_Back() const;
    bool Options_Start() const;
    bool PSButton_Mode() const;
    bool Touchpad() const;

    bool Charging() const;
    bool Audio() const;
    bool Mic() const;
    uint8_t Battery() const;

    // Direct access to the current state if needed
    const F710State &state() const;

private:
    friend void F710_handleReport(const uint8_t *data, int length);
};

// Global instance, similar to the PS4 object in common Arduino libraries.
extern F710Class F710;

// Internal hook used by the USB host code to feed raw HID reports into
// the F710 abstraction. Do not call this from user code.
void F710_handleReport(const uint8_t *data, int length);

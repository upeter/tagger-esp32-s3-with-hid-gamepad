#include "f710_gamepad.h"

#include <string.h>
#include <cstdio>
#include "esp_log.h"

static const char *TAG_F710 = "F710";

static F710State s_state{};
static F710NotifyCallback s_notify_cb = nullptr;
static bool s_verbose_report_logging = false;

F710Class F710;

void F710Class::attach(F710NotifyCallback cb)
{
    s_notify_cb = cb;
}

void F710Class::setVerboseReportLogging(bool enabled)
{
    s_verbose_report_logging = enabled;
}

// Helper to map signed 16-bit axis to 0-255 range.
static uint8_t axis16_to_u8(int16_t v)
{
    int32_t vv = (int32_t)v + 32768; // range now [0, 65535]
    if (vv < 0) {
        vv = 0;
    } else if (vv > 65535) {
        vv = 65535;
    }
    return static_cast<uint8_t>(vv >> 8); // 0..255
}

uint8_t F710Class::LStickX_LX() const { return axis16_to_u8(s_state.lStickX); }
uint8_t F710Class::LStickY_LY() const { return axis16_to_u8(s_state.lStickY); }
uint8_t F710Class::RStickX_RX() const { return axis16_to_u8(s_state.rStickX); }
uint8_t F710Class::RStickY_RY() const { return axis16_to_u8(s_state.rStickY); }

bool F710Class::Left() const { return s_state.left; }
bool F710Class::Down() const { return s_state.down; }
bool F710Class::Right() const { return s_state.right; }
bool F710Class::Up() const { return s_state.up; }

bool F710Class::Square_X() const { return s_state.square_X; }
bool F710Class::Cross_A() const { return s_state.cross_A; }
bool F710Class::Circle_B() const { return s_state.circle_B; }
bool F710Class::Triangle_Y() const { return s_state.triangle_Y; }

bool F710Class::L1_LB() const { return s_state.l1_LB; }
bool F710Class::R1_RB() const { return s_state.r1_RB; }
bool F710Class::L2_LT() const { return s_state.l2_LT; }
bool F710Class::R2_RT() const { return s_state.r2_RT; }

bool F710Class::Share_Back() const { return s_state.share_Back; }
bool F710Class::Options_Start() const { return s_state.options_Start; }
bool F710Class::PSButton_Mode() const { return s_state.psButton_Mode; }
bool F710Class::Touchpad() const { return s_state.touchpad; }

bool F710Class::Charging() const { return s_state.charging; }
bool F710Class::Audio() const { return s_state.audio; }
bool F710Class::Mic() const { return s_state.mic; }
uint8_t F710Class::Battery() const { return s_state.battery; }

const F710State &F710Class::state() const
{
    return s_state;
}

// Very lightweight decoder for the F710 in XInput mode. This is based on
// typical XInput-style reports. It focuses on the 16-bit stick axes and
// leaves the rest of the mapping easy to refine later using the raw bytes.
void F710_handleReport(const uint8_t *data, int length)
{
    if (data == nullptr || length <= 0) {
        return;
    }

    // Log first bytes of the raw report in hex for debugging/mapping.
    char hex_buf[64] = {0};
    int pos = 0;
    int max_bytes = length < 12 ? length : 12;
    for (int i = 0; i < max_bytes && pos < (int)sizeof(hex_buf) - 3; i++) {
        int written = snprintf(&hex_buf[pos], sizeof(hex_buf) - pos, "%02X ", data[i]);
        if (written <= 0) {
            break;
        }
        pos += written;
    }

    // Decode buttons and axes according to the standard XInput layout.
    // The F710 adds a 2-byte header before the XInput state.
    if (length >= 14) {
        // 16-bit button bitmap (XInput wButtons)
        uint16_t wButtons = (uint16_t)data[2] | ((uint16_t)data[3] << 8);

        // Digital d-pad
        s_state.up    = (wButtons & 0x0001) != 0;
        s_state.down  = (wButtons & 0x0002) != 0;
        s_state.left  = (wButtons & 0x0004) != 0;
        s_state.right = (wButtons & 0x0008) != 0;

        // Start/Back mapped to PS4-style Share/Options
        s_state.options_Start = (wButtons & 0x0010) != 0; // Start
        s_state.share_Back    = (wButtons & 0x0020) != 0; // Back

        // Shoulder buttons
        s_state.l1_LB = (wButtons & 0x0100) != 0; // LB
        s_state.r1_RB = (wButtons & 0x0200) != 0; // RB

        // Face buttons: map XInput ABXY to PS4 Cross/Circle/Square/Triangle
        // A -> Cross, B -> Circle, X -> Square, Y -> Triangle
        s_state.cross_A    = (wButtons & 0x1000) != 0; // A
        s_state.circle_B   = (wButtons & 0x2000) != 0; // B
        s_state.square_X   = (wButtons & 0x4000) != 0; // X
        s_state.triangle_Y = (wButtons & 0x8000) != 0; // Y

        // Analog triggers as simple digital L2/R2 flags for now.
        uint8_t lt = data[4];
        uint8_t rt = data[5];
        s_state.l2_LT = lt > 0;
        s_state.r2_RT = rt > 0;

        // Thumb stick axes: signed 16-bit little-endian values
        s_state.lStickX = (int16_t)((uint16_t)data[6] | ((uint16_t)data[7] << 8));
        s_state.lStickY = (int16_t)((uint16_t)data[8] | ((uint16_t)data[9] << 8));
        s_state.rStickX = (int16_t)((uint16_t)data[10] | ((uint16_t)data[11] << 8));
        s_state.rStickY = (int16_t)((uint16_t)data[12] | ((uint16_t)data[13] << 8));

        // Build a short list of active buttons/d-pad for easier inspection
        char active[128] = {0};
        int apos = 0;
        auto append_flag = [&](bool cond, const char *name) {
            if (!cond || apos >= (int)sizeof(active) - 2) {
                return;
            }
            int written = snprintf(&active[apos], sizeof(active) - apos, "%s ", name);
            if (written > 0) {
                apos += written;
            }
        };

        append_flag(s_state.up, "UP");
        append_flag(s_state.down, "DOWN");
        append_flag(s_state.left, "LEFT");
        append_flag(s_state.right, "RIGHT");
        append_flag(s_state.square_X, "SQUARE_X");
        append_flag(s_state.cross_A, "CROSS_A");
        append_flag(s_state.circle_B, "CIRCLE_B");
        append_flag(s_state.triangle_Y, "TRIANGLE_Y");
        append_flag(s_state.l1_LB, "L1_LB");
        append_flag(s_state.r1_RB, "R1_RB");
        append_flag(s_state.l2_LT, "L2_LT");
        append_flag(s_state.r2_RT, "R2_RT");
        append_flag(s_state.share_Back, "SHARE_BACK");
        append_flag(s_state.options_Start, "OPTIONS_START");

        if (s_verbose_report_logging) {
            ESP_LOGI(TAG_F710,
                     "len=%d raw=%s wButtons=0x%04x lt=%u rt=%u LX=%d LY=%d RX=%d RY=%d active=[%s]",
                     length,
                     hex_buf,
                     wButtons,
                     (unsigned)lt,
                     (unsigned)rt,
                     s_state.lStickX,
                     s_state.lStickY,
                     s_state.rStickX,
                     s_state.rStickY,
                     active);
        }
    }

    if (s_notify_cb) {
        s_notify_cb(s_state);
    }
}

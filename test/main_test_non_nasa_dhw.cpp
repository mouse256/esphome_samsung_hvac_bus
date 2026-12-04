// Regression test for Non-NASA outdoor-unit status commands on a heat pump in DHW mode.
// Frames below are reconstructed from warmtepomp-f1f2-logs-dhw-on.txt (Samsung heat pump,
// outdoor unit c8, indoor unit 00, DHW running): CmdC0 op_mode=0x8a with compressor on and
// 4-way valve active, discharge 59C, sump 55C, inverter 36 Hz / 6.0 A / 304 V / 182.4 W,
// EEV_B=9216. Verifies that process_non_nasa_packet() publishes the decoded fields that
// were previously parsed but dropped: CmdC0 (0xC0xx), CmdC1 (0xC1xx), CmdF1 (0xF1xx) and
// CmdF3 (power/current/voltage/energy + 0xF3xx).
#include "test_stuff.h"
#include "../components/samsung_ac/protocol_non_nasa.h"
#include <cmath>
#include <map>

using namespace std;
using namespace esphome::samsung_ac;

// Frames as captured on the bus (32 src dst cmd <8 payload bytes> crc 34), DHW-on log:
static const string C0_DHW = "32c800c08a0084003f00723c7734"; // op 0x8a, 4way+comp, out 8C, disch 59C, cond 5C
static const string C1_DHW = "32c800c1000000006e0000006734"; // sump 55C
static const string F0_DHW = "32c800f000242424010000001d34"; // freqs 36Hz, bldc fan 1, err 0
static const string F1_DHW = "32c800f1007e2400000000a0c334"; // EEV A=126 B=9216 C=0 D=160
static const string F3_DHW = "32c800f3243300003c9800008834"; // 36Hz max, 5.1kW, 6.0A, 304V -> 182.4W

// Frames from warmtepomp-f1f2-logs-heating-on.txt (heating mode, outdoor 0C):
// Cmd1C 09:51:11 raw 00eb0119011901c3 -> room 23.5C, water outlet 28.1C, water2 28.1C, tank 45.1C
// (display showed water 28.1, tank 45.1, room 23.5, outdoor 0.0 at that time)
static const string C1C_HEAT = "3200c81c00eb0119011901c3fd34";
// CmdC0 with condenser mid raw 0x2e: must decode as -9C, not wrap to 247C
static const string C0_NEG = "32c800c08a0084003700692e7634";
// CmdC3 from the logs: power factor byte data[3] = 0 idle, 0x3f (63%) DHW, 0x56 (86%) heating
static const string C3_HEAT = "32c800c300000056001000004d34";
static const string C3_DHW = "32c800c30000003f001000002434";

static void feed(DebugTarget &target, const string &hex)
{
    auto data = hex_to_bytes(hex);
    for (size_t i = 0; i < data.size(); i++)
    {
        vector<uint8_t> buf(data.begin(), data.begin() + i + 1);
        process_data(buf, &target);
    }
}

int main()
{
    DebugTarget target;

    // custom sensors seen so far: message -> last value
    map<uint16_t, float> custom;
    struct Rec : public MessageTarget
    {
        // not used; kept simple below
    };
    (void)sizeof(Rec);

    // Use DebugTarget but capture custom sensor values via a small wrapper target
    class RecTarget : public DebugTarget
    {
    public:
        map<uint16_t, float> custom;
        void set_custom_sensor(const std::string address, uint16_t message_number, float value) override
        {
            custom[message_number] = value;
            DebugTarget::set_custom_sensor(address, message_number, value);
        }
    } t;

    feed(t, C0_DHW);
    auto custom_after_c0 = t.custom; // snapshot before C0_NEG overwrites 0xC0xx values
    feed(t, C1_DHW);
    feed(t, F0_DHW);
    feed(t, F1_DHW);
    feed(t, C3_DHW);  // PF 0.63 before F3, as on the real bus (C3 and F3 rotate)
    feed(t, F3_DHW);
    feed(t, F3_DHW); // second sample so the cumulative energy tracker has a delta
    feed(t, C1C_HEAT);
    feed(t, C0_NEG);
    feed(t, C3_HEAT); // PF 0.86
    feed(t, F3_DHW);  // F3 again with the heating PF now in effect

    int failures = 0;
    auto check = [&](bool ok, const string &what)
    {
        cout << (ok ? "PASS " : "FAIL ") << what << endl;
        if (!ok)
            failures++;
    };
    auto near = [](float a, float b) { return fabs(a - b) < 0.01f; };

    // CmdC0 (custom sensors checked against the snapshot taken right after the DHW C0 frame;
    // last_set_outdoor_temperature_value now holds the C0_NEG frame's 0C, checked below)
    check(custom_after_c0.count(0xC001) && near(custom_after_c0[0xC001], 0x8a), "C0 op mode 0x8a via 0xC001");
    check(custom_after_c0.count(0xC002) && near(custom_after_c0[0xC002], 1.0f), "C0 4-way valve on via 0xC002");
    check(custom_after_c0.count(0xC003) && near(custom_after_c0[0xC003], 0.0f), "C0 hot gas bypass off via 0xC003");
    check(custom_after_c0.count(0xC004) && near(custom_after_c0[0xC004], 1.0f), "C0 compressor on via 0xC004");
    check(custom_after_c0.count(0xC006) && near(custom_after_c0[0xC006], 59.0f), "C0 discharge temp 59C via 0xC006");
    check(custom_after_c0.count(0xC007) && near(custom_after_c0[0xC007], 5.0f), "C0 condenser mid temp 5C via 0xC007");

    // CmdC1
    check(t.custom.count(0xC101) && near(t.custom[0xC101], 55.0f), "C1 sump temp 55C via 0xC101");

    // CmdF0 (pre-existing behaviour)
    check(t.last_set_error_code_address == "c8" && t.last_set_error_code_value == 0, "F0 error code 0");
    check(t.custom.count(0xF007) && near(t.custom[0xF007], 36.0f), "F0 inverter current freq 36Hz via 0xF007");

    // CmdF1
    check(t.custom.count(0xF101) && near(t.custom[0xF101], 126.0f), "F1 EEV_A=126 via 0xF101");
    check(t.custom.count(0xF102) && near(t.custom[0xF102], 9216.0f), "F1 EEV_B=9216 via 0xF102");
    check(t.custom.count(0xF104) && near(t.custom[0xF104], 160.0f), "F1 EEV_D=160 via 0xF104");

    // CmdF3 -> dedicated power sensors (same as Cmd8D) + custom sensors
    // F3 power = current x voltage (no 0.1 factor): 6.0 A x 304 V = 1824 W
    // (the old formula with *0.1 gave 182.4 W, ~10x too low vs. real measurements)
    check(t.last_set_outdoor_instantaneous_power_address == "c8" && near(t.last_set_outdoor_instantaneous_power_value, 1824.0f), "F3 instantaneous power 1824W (I x V)");
    check(near(t.last_set_outdoor_current_value, 6.0f), "F3 current 6.0A (pre-filter)");
    check(near(t.last_set_outdoor_voltage_value, 304.0f), "F3 voltage 304V");
    check(t.last_set_outdoor_cumulative_energy_address == "c8", "F3 cumulative energy published");
    check(t.custom.count(0xF301) && near(t.custom[0xF301], 36.0f), "F3 max freq 36Hz via 0xF301");
    check(t.custom.count(0xF302) && near(t.custom[0xF302], 5.1f), "F3 capacity requirement 5.1kW via 0xF302");

    // Cmd1C (heating log, matches display ground truth)
    check(t.custom.count(0x1C01) && near(t.custom[0x1C01], 23.5f), "1C room temp 23.5C via 0x1C01");
    check(t.custom.count(0x1C02) && near(t.custom[0x1C02], 28.1f), "1C water outlet temp 28.1C via 0x1C02");
    check(t.custom.count(0x1C03) && near(t.custom[0x1C03], 28.1f), "1C water temp 2 28.1C via 0x1C03");
    check(t.custom.count(0x1C04) && near(t.custom[0x1C04], 45.1f), "1C DHW tank temp 45.1C via 0x1C04");

    // negative temperature must not wrap (condenser mid raw 0x2e -> -9C, was 247C)
    check(t.custom.count(0xC007) && near(t.custom[0xC007], -9.0f), "C0 condenser mid -9C (signed) via 0xC007");
    check(near(t.last_set_outdoor_temperature_value, 0.0f), "C0 outdoor temp 0C");

    // CmdC3 power factor + F3 estimated AC power (1824 W x 0.86 = 1568.64 W)
    check(t.custom.count(0xC301) && near(t.custom[0xC301], 0.86f), "C3 power factor 0.86 via 0xC301");
    check(t.custom.count(0xF303) && near(t.custom[0xF303], 1824.0f * 0.86f), "F3 est. AC power 1824W x PF 0.86 via 0xF303");

    cout << (failures == 0 ? "ALL PASS" : to_string(failures) + " FAILURES") << endl;
    return failures == 0 ? 0 : 1;
}

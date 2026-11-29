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
    feed(t, C1_DHW);
    feed(t, F0_DHW);
    feed(t, F1_DHW);
    feed(t, F3_DHW);
    feed(t, F3_DHW); // second sample so the cumulative energy tracker has a delta

    int failures = 0;
    auto check = [&](bool ok, const string &what)
    {
        cout << (ok ? "PASS " : "FAIL ") << what << endl;
        if (!ok)
            failures++;
    };
    auto near = [](float a, float b) { return fabs(a - b) < 0.01f; };

    // CmdC0
    check(t.last_set_outdoor_temperature_address == "c8" && near(t.last_set_outdoor_temperature_value, 8.0f), "C0 outdoor temp 8C");
    check(t.custom.count(0xC001) && near(t.custom[0xC001], 0x8a), "C0 op mode 0x8a via 0xC001");
    check(t.custom.count(0xC002) && near(t.custom[0xC002], 1.0f), "C0 4-way valve on via 0xC002");
    check(t.custom.count(0xC003) && near(t.custom[0xC003], 0.0f), "C0 hot gas bypass off via 0xC003");
    check(t.custom.count(0xC004) && near(t.custom[0xC004], 1.0f), "C0 compressor on via 0xC004");
    check(t.custom.count(0xC006) && near(t.custom[0xC006], 59.0f), "C0 discharge temp 59C via 0xC006");
    check(t.custom.count(0xC007) && near(t.custom[0xC007], 5.0f), "C0 condenser mid temp 5C via 0xC007");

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
    check(t.last_set_outdoor_instantaneous_power_address == "c8" && near(t.last_set_outdoor_instantaneous_power_value, 182.4f), "F3 instantaneous power 182.4W");
    check(near(t.last_set_outdoor_current_value, 6.0f), "F3 current 6.0A (pre-filter)");
    check(near(t.last_set_outdoor_voltage_value, 304.0f), "F3 voltage 304V");
    check(t.last_set_outdoor_cumulative_energy_address == "c8", "F3 cumulative energy published");
    check(t.custom.count(0xF301) && near(t.custom[0xF301], 36.0f), "F3 max freq 36Hz via 0xF301");
    check(t.custom.count(0xF302) && near(t.custom[0xF302], 5.1f), "F3 capacity requirement 5.1kW via 0xF302");

    cout << (failures == 0 ? "ALL PASS" : to_string(failures) + " FAILURES") << endl;
    return failures == 0 ? 0 : 1;
}

// hat_drv8873 — TI DRV8873S (SPI variant) driver for the YAW HAT controller.
//
// Multi-instance: one Drv8873 per chip, all sharing the same SPI bus.
// nSLEEP is shared across all four chips; toggle it via Drv8873::wake_all()
// once at startup, before any per-chip configure_*() call.

#pragma once

#include <cstdint>
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_err.h"

namespace hat {

// ---------- DRV8873S register addresses (datasheet table 7-3) ----------
namespace drv_reg {
    constexpr uint8_t FAULT_STATUS = 0x00;
    constexpr uint8_t DIAG_STATUS  = 0x01;
    constexpr uint8_t IC1_CONTROL  = 0x02;
    constexpr uint8_t IC2_CONTROL  = 0x03;
    constexpr uint8_t IC3_CONTROL  = 0x04;
    constexpr uint8_t IC4_CONTROL  = 0x05;
}

// ---------- IC4 ITRIP level (current chopping threshold) ----------
enum class ItripLevel : uint8_t {
    A_4_0 = 0,   // 4.0 A
    A_5_4 = 1,   // 5.4 A  (V1 default)
    A_6_5 = 2,   // 6.5 A
    A_7_0 = 3,   // 7.0 A
};

// ---------- IC2 OCP behaviour ----------
enum class OcpMode : uint8_t {
    LATCHED      = 0,   // OCP latches the fault until CLR_FLT
    RETRY        = 1,   // auto-retry after t_retry
    REPORT_ONLY  = 2,   // report fault, do not disable outputs
    NO_ACTION    = 3,   // ignore OCP entirely (don't use in production)
};

// ---------- Decoded SDO status header + fault register ----------
struct Fault {
    uint8_t raw_status;     // bits 13..8 of the SDO frame
    uint8_t raw_data;       // bits 7..0  (register payload)
    bool valid;             // SDO header bits 15..14 == 0b11 (chip is alive)

    bool old;               // open-load detected
    bool tsd;               // thermal shutdown
    bool ocp;               // overcurrent
    bool cpuv;              // charge-pump under-voltage
    bool uvlo;              // VM under-voltage
    bool otw;               // over-temperature warning

    bool any() const { return old || tsd || ocp || cpuv || uvlo || otw; }
    bool fatal() const { return tsd || ocp || cpuv || uvlo; }
};

// ---------- Per-chip configuration ----------
struct Drv8873Config {
    spi_host_device_t host = SPI2_HOST;
    int cs_gpio            = -1;
    int spi_clock_hz       = 1'000'000;     // 1 MHz; spec max is 10 MHz
    int input_delay_ns     = 1000;          // GPIO matrix routing slack
};

class Drv8873 {
public:
    Drv8873() = default;
    ~Drv8873();

    Drv8873(const Drv8873&) = delete;
    Drv8873& operator=(const Drv8873&) = delete;

    // Configure shared nSLEEP and wake all DRV8873 chips on the bus.
    // Call once before any chip's configure_default_protection().
    static esp_err_t init_shared_nsleep(int nsleep_gpio);
    static esp_err_t sleep_all(bool sleep);   // true = nSLEEP low, drivers off

    // Configure shared DISABLE bus (HW-mod on YAW HAT V2: all four DISABLE
    // pins tied together to one GPIO). MUST be called *before*
    // init_shared_nsleep() so that chips wake with DISABLE driven LOW (=
    // operating). Without it, chips wake into the IC1.MODE default (PWM)
    // which can never be changed via SPI alone.
    static esp_err_t init_shared_disable(int disable_gpio);
    static esp_err_t set_disable(bool disable);  // true = HIGH (Hi-Z), false = LOW (operating)

    // Pulse DISABLE LOW → HIGH → LOW. The HIGH→LOW edge latches each
    // chip's IC1.MODE bits into the bridge logic. After SPI-writing IC1
    // with the desired MODE, call this to commit it.
    static esp_err_t pulse_disable_latch_mode(int high_us = 10);

    // Add this chip to the SPI bus. The bus must already be initialized
    // (spi_bus_initialize) before calling.
    esp_err_t init(const Drv8873Config& cfg);

    // Apply the YAW V2 protection baseline:
    //   IC1: PH/EN mode, SR 10.8 V/us, TOFF 40us, SPI controls IN1/IN2
    //   IC2: OCP=latched, OCP_T_RETRY=4ms, TSD=retry, OTW report off, ITRIP not reported
    //   IC3: unlock IC1, OUT1/OUT2 enabled, PH_IN1/PH_IN2 disabled (motor stopped)
    //   IC4: ITRIP enabled at the requested level
    // Outputs do *not* spin: PH_IN bits are 0 in IC3.
    esp_err_t configure_default_protection(ItripLevel itrip = ItripLevel::A_5_4);

    // Granular configuration knobs (call after configure_default_protection
    // to override individual settings).
    esp_err_t set_itrip_level(ItripLevel level);
    esp_err_t set_ocp_mode(OcpMode mode);
    esp_err_t enable_outputs(bool en);     // IC3 OUT1_EN / OUT2_EN

    // Read FAULT_STATUS — also pulls fault flags from the SDO header.
    // The SDO header is identical on every read, but reading FAULT_STATUS
    // also gives meaningful payload (per-fault bits in the data byte).
    esp_err_t read_fault(Fault& out);

    // Clear latched faults (IC3 CLR_FLT bit). For OCP latched mode this
    // is the only way to re-enable the outputs short of a full nSLEEP toggle.
    esp_err_t clear_fault();

    // SPI-driven motor commands: direction is set by register writes, not
    // by the EN/PH pins. Use these when IC1 is set
    // to MODE_PWM | SPI_IN_REG — IN1/IN2 are read from IC3's PH_IN1 /
    // PH_IN2 bits and the hardware EN/PH pins are ignored.
    //
    //   IC3[1] = PH_IN1 → IN1 (drives OUT1 high when set)
    //   IC3[0] = PH_IN2 → IN2 (drives OUT2 high when set)
    //
    // Combined with UNLOCK_IC1 (0x40) and OUT_EN (0x00 in bits 3:2):
    //   forward (table goes one way):  IC3 = 0x41 (PH_IN2)
    //   reverse (the other way):       IC3 = 0x42 (PH_IN1)
    //   coast (both LS on, slow decay):IC3 = 0x40
    //   high-side brake (both HS on):  IC3 = 0x43
    enum class SpiCmd : uint8_t {
        // IH (MODE_PWM) interpretation:
        COAST          = 0x40,   // UNLOCK_IC1 | OUT_EN | both PH_IN low
        FORWARD        = 0x41,   // + PH_IN2 → IH IN1=0, IN2=1
        REVERSE        = 0x42,   // + PH_IN1 → IH IN1=1, IN2=0
        HIGH_SIDE_BRAKE= 0x43,   // both PH_IN — both HS on

        // PH/EN (MODE_PH_EN) interpretation: PH_IN1 maps to EN, PH_IN2
        // maps to PH. Use these when IC1 has SPI_IN_REG | MODE_PH_EN.
        PHEN_COAST     = 0x40,   // EN=0, PH irrelevant
        PHEN_UP        = 0x42,   // PH_IN1=EN=1, PH_IN2=PH=0 → forward
        PHEN_DOWN      = 0x43,   // PH_IN1=EN=1, PH_IN2=PH=1 → reverse
    };
    esp_err_t spi_motor_cmd(SpiCmd cmd);

    // Raw register access. Returns the SDO status header in *status_out
    // (low 6 bits = fault flags) and the register payload in *data_out.
    esp_err_t read_register(uint8_t addr, uint8_t* data_out, uint8_t* status_out = nullptr);
    esp_err_t write_register(uint8_t addr, uint8_t data);

    // Write-then-read-back: useful for verifying that a config register
    // actually latched the value we wrote. Returns ESP_ERR_INVALID_RESPONSE
    // on mismatch.
    esp_err_t write_register_verified(uint8_t addr, uint8_t data);

    int cs_gpio() const { return cfg_.cs_gpio; }

private:
    Drv8873Config cfg_{};
    spi_device_handle_t spi_ = nullptr;

    static constexpr uint16_t FRAME_READ  = 0x4000;
    static constexpr uint16_t FRAME_WRITE = 0x0000;

    esp_err_t xfer16_(uint16_t cmd, uint16_t* rx_out);

    static int s_nsleep_gpio_;
    static int s_disable_gpio_;
};

}  // namespace hat

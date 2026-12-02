#include "hat_drv8873.hpp"

#include <cstring>
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace hat {

namespace {
constexpr const char* TAG = "hat_drv8873";

// ---------- IC1 bit layout ----------
namespace ic1 {
    // bits[1:0] MODE
    constexpr uint8_t MODE_PH_EN     = (0x00 << 0);
    constexpr uint8_t MODE_PWM       = (0x01 << 0);
    // bits[4:2] SR (slew rate, V/us)
    constexpr uint8_t SR_10_8V       = (0x04 << 2);
    // bit[5] SPI_IN: 0 = pin inputs, 1 = SPI register inputs
    constexpr uint8_t SPI_IN_PINS    = (0x00 << 5);
    constexpr uint8_t SPI_IN_REG     = (0x01 << 5);
    // bits[7:6] TOFF
    constexpr uint8_t TOFF_40US      = (0x01 << 6);
}

// ---------- IC2 bit layout ----------
namespace ic2 {
    // bits[1:0] OCP_MODE
    // bits[3:2] OCP_T_RETRY
    constexpr uint8_t OCP_T_RETRY_4MS = (0x03 << 2);
    // bit[4] DIS_CPUV
    // bit[5] OTW_REP
    constexpr uint8_t OTW_REP_OFF     = (0x00 << 5);
    constexpr uint8_t OTW_REP_ON      = (0x01 << 5);
    // bit[6] TSD_MODE
    constexpr uint8_t TSD_MODE_RETRY  = (0x01 << 6);
    // bit[7] ITRIP_REP — reports ITRIP current-chopping events as a fault.
    // Useful when diagnosing "driver heats but motor doesn't move": if the
    // chip is silently chopping to limit current under stall, this bit
    // makes that visible in the FAULT register.
    constexpr uint8_t ITRIP_NOT_REP   = (0x00 << 7);
    constexpr uint8_t ITRIP_REP       = (0x01 << 7);
}

// ---------- IC3 bit layout ----------
namespace ic3 {
    constexpr uint8_t PH_IN1_DIS     = (0x00 << 1);
    constexpr uint8_t PH_IN2_DIS     = (0x00 << 0);
    constexpr uint8_t OUT1_EN        = (0x00 << 3);   // active-low ish — 0 = enabled
    constexpr uint8_t OUT2_EN        = (0x00 << 2);
    constexpr uint8_t OUT1_DIS       = (0x01 << 3);
    constexpr uint8_t OUT2_DIS       = (0x01 << 2);
    constexpr uint8_t LOCK_IC1       = (0x03 << 4);
    constexpr uint8_t UNLOCK_IC1     = (0x04 << 4);
    constexpr uint8_t CLR_FLT        = (0x01 << 7);
}

// ---------- IC4 bit layout ----------
namespace ic4 {
    constexpr uint8_t EN_ITRIP          = (0x00 << 0);  // ITRIP enabled on OUT1+OUT2
    constexpr uint8_t DIS_ITRIP         = (0x03 << 0);
    // bits[3:2] ITRIP_LVL
    constexpr uint8_t OLD_ACTIVE_DIS    = (0x00 << 4);
    constexpr uint8_t OLD_ACTIVE_MODE_EN= (0x01 << 4);  // open-load detect during driving
    constexpr uint8_t OLD_DLY_300US     = (0x00 << 5);
    constexpr uint8_t EN_OLP            = (0x01 << 7);
}

uint16_t make_read_frame(uint8_t addr) {
    return static_cast<uint16_t>(0x4000 | ((addr & 0x1F) << 9));
}
uint16_t make_write_frame(uint8_t addr, uint8_t data) {
    return static_cast<uint16_t>(((addr & 0x1F) << 9) | data);
}

// Decode the SDO frame returned by every DRV8873S transaction.
// Header (bits 15..8): "11" + OTW UVLO CPUV OCP TSD OLD
// Payload (bits 7..0): register data
Fault decode_sdo(uint16_t sdo, uint8_t* status_byte_out = nullptr) {
    Fault f{};
    const uint8_t status = static_cast<uint8_t>(sdo >> 8);
    f.raw_status = status;
    f.raw_data   = static_cast<uint8_t>(sdo & 0xFF);
    if (status_byte_out) *status_byte_out = status;

    f.valid = ((status & 0xC0) == 0xC0);
    f.otw   = (status & 0x20) != 0;
    f.uvlo  = (status & 0x10) != 0;
    f.cpuv  = (status & 0x08) != 0;
    f.ocp   = (status & 0x04) != 0;
    f.tsd   = (status & 0x02) != 0;
    f.old   = (status & 0x01) != 0;
    return f;
}

}  // namespace

int Drv8873::s_nsleep_gpio_  = -1;
int Drv8873::s_disable_gpio_ = -1;

// ===================================================================
// Static / shared nSLEEP helpers
// ===================================================================

esp_err_t Drv8873::init_shared_nsleep(int nsleep_gpio) {
    s_nsleep_gpio_ = nsleep_gpio;
    gpio_config_t io = {};
    io.pin_bit_mask = 1ULL << nsleep_gpio;
    io.mode         = GPIO_MODE_OUTPUT;
    io.pull_up_en   = GPIO_PULLUP_DISABLE;
    io.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io.intr_type    = GPIO_INTR_DISABLE;
    esp_err_t err = gpio_config(&io);
    if (err != ESP_OK) return err;

    // Drive low, hold for >20 us, then high. Datasheet: tWAKE >= 1 ms;
    // we pad it generously so the charge pump and internal LDOs settle.
    gpio_set_level(static_cast<gpio_num_t>(nsleep_gpio), 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(static_cast<gpio_num_t>(nsleep_gpio), 1);
    vTaskDelay(pdMS_TO_TICKS(50));
    ESP_LOGI(TAG, "shared nSLEEP=GPIO%d  → all DRV8873 awake", nsleep_gpio);
    return ESP_OK;
}

esp_err_t Drv8873::sleep_all(bool sleep) {
    if (s_nsleep_gpio_ < 0) return ESP_ERR_INVALID_STATE;
    return gpio_set_level(static_cast<gpio_num_t>(s_nsleep_gpio_), sleep ? 0 : 1);
}

// ===================================================================
// Shared DISABLE bus (HW-mod: all 4 chip DISABLE pins on one GPIO)
// ===================================================================

esp_err_t Drv8873::init_shared_disable(int disable_gpio) {
    s_disable_gpio_ = disable_gpio;
    gpio_config_t io = {};
    io.pin_bit_mask = 1ULL << disable_gpio;
    io.mode         = GPIO_MODE_OUTPUT;
    io.pull_up_en   = GPIO_PULLUP_DISABLE;
    io.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io.intr_type    = GPIO_INTR_DISABLE;
    esp_err_t err = gpio_config(&io);
    if (err != ESP_OK) return err;

    // Drive LOW *before* nSLEEP wake — chip's internal pull-up otherwise
    // leaves DISABLE high (= bridges Hi-Z) and the IC1.MODE default latches
    // into the bridge logic on the wake event. We want chips to come up
    // operating so the first MODE latch can be controlled by us later.
    gpio_set_level(static_cast<gpio_num_t>(disable_gpio), 0);
    ESP_LOGI(TAG, "shared DISABLE=GPIO%d  (driven LOW = operating)", disable_gpio);
    return ESP_OK;
}

esp_err_t Drv8873::set_disable(bool disable) {
    if (s_disable_gpio_ < 0) return ESP_ERR_INVALID_STATE;
    return gpio_set_level(static_cast<gpio_num_t>(s_disable_gpio_), disable ? 1 : 0);
}

esp_err_t Drv8873::pulse_disable_latch_mode(int high_us) {
    if (s_disable_gpio_ < 0) return ESP_ERR_INVALID_STATE;
    if (high_us < 5) high_us = 5;     // > 2.5 µs deglitch (datasheet)
    gpio_set_level(static_cast<gpio_num_t>(s_disable_gpio_), 1);
    esp_rom_delay_us(high_us);
    gpio_set_level(static_cast<gpio_num_t>(s_disable_gpio_), 0);
    // Allow the bridge driver a moment to re-arm before SPI / output drive.
    esp_rom_delay_us(50);
    return ESP_OK;
}

// ===================================================================
// Per-chip lifecycle
// ===================================================================

Drv8873::~Drv8873() {
    if (spi_) {
        spi_bus_remove_device(spi_);
        spi_ = nullptr;
    }
}

esp_err_t Drv8873::init(const Drv8873Config& cfg) {
    cfg_ = cfg;

    spi_device_interface_config_t dev = {};
    dev.mode             = 1;                       // CPOL=0, CPHA=1
    dev.clock_speed_hz   = cfg.spi_clock_hz;
    dev.spics_io_num     = cfg.cs_gpio;
    dev.queue_size       = 1;
    dev.input_delay_ns   = cfg.input_delay_ns;
    dev.cs_ena_pretrans  = 1;
    dev.cs_ena_posttrans = 1;

    esp_err_t err = spi_bus_add_device(cfg.host, &dev, &spi_);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "CS=GPIO%d  spi_bus_add_device: %s",
                 cfg.cs_gpio, esp_err_to_name(err));
        return err;
    }
    ESP_LOGI(TAG, "CS=GPIO%d  attached to SPI host %d", cfg.cs_gpio, (int)cfg.host);
    return ESP_OK;
}

// ===================================================================
// SPI transfer
// ===================================================================

esp_err_t Drv8873::xfer16_(uint16_t cmd, uint16_t* rx_out) {
    spi_transaction_t t = {};
    t.length   = 16;
    t.rxlength = 16;
    t.flags    = SPI_TRANS_USE_TXDATA | SPI_TRANS_USE_RXDATA;
    t.tx_data[0] = static_cast<uint8_t>(cmd >> 8);
    t.tx_data[1] = static_cast<uint8_t>(cmd & 0xFF);

    esp_err_t err = spi_device_polling_transmit(spi_, &t);
    if (err != ESP_OK) return err;

    if (rx_out) {
        *rx_out = (static_cast<uint16_t>(t.rx_data[0]) << 8) | t.rx_data[1];
    }
    return ESP_OK;
}

esp_err_t Drv8873::read_register(uint8_t addr, uint8_t* data_out, uint8_t* status_out) {
    uint16_t rx = 0;
    esp_err_t err = xfer16_(make_read_frame(addr), &rx);
    if (err != ESP_OK) return err;
    if (data_out)   *data_out   = static_cast<uint8_t>(rx & 0xFF);
    if (status_out) *status_out = static_cast<uint8_t>(rx >> 8);
    return ESP_OK;
}

esp_err_t Drv8873::write_register(uint8_t addr, uint8_t data) {
    return xfer16_(make_write_frame(addr, data), nullptr);
}

esp_err_t Drv8873::write_register_verified(uint8_t addr, uint8_t data) {
    esp_err_t err = write_register(addr, data);
    if (err != ESP_OK) return err;

    // The DRV8873S returns the *previous* register value on each frame;
    // doing two reads guarantees the latched-after-write value.
    uint8_t echo = 0xFF;
    uint8_t status = 0;
    err = read_register(addr, &echo, &status);
    if (err != ESP_OK) return err;
    err = read_register(addr, &echo, &status);
    if (err != ESP_OK) return err;

    // Header bits must be "11" — chip alive. If not, fail loudly.
    if ((status & 0xC0) != 0xC0) {
        ESP_LOGW(TAG, "CS=GPIO%d  reg 0x%02X verify: SDO header 0x%02X (chip not alive?)",
                 cfg_.cs_gpio, addr, status);
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (echo != data) {
        ESP_LOGW(TAG, "CS=GPIO%d  reg 0x%02X verify: wrote 0x%02X, read back 0x%02X",
                 cfg_.cs_gpio, addr, data, echo);
        return ESP_ERR_INVALID_RESPONSE;
    }
    return ESP_OK;
}

// ===================================================================
// High-level config
// ===================================================================

esp_err_t Drv8873::configure_default_protection(ItripLevel itrip) {
    using namespace ic1;
    using namespace ic2;
    using namespace ic3;
    using namespace ic4;

    // IC1: PH/EN mode, TOFF=40us, SR=10.8V/us, INx come from hardware pins.
    //
    // The DRV8873S latches MODE only on the falling edge of the dedicated
    // DISABLE pin. On YAW HAT V2 the four DISABLE pins are HW-modded to a
    // shared GPIO; init_shared_disable() must have already configured it.
    // We pulse DISABLE low→high→low after this write so the new MODE
    // commits into the bridge logic.
    const uint8_t ic1_val = TOFF_40US | SPI_IN_PINS | SR_10_8V | MODE_PH_EN;
    esp_err_t err = write_register_verified(drv_reg::IC1_CONTROL, ic1_val);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "CS=GPIO%d  IC1 verify failed", cfg_.cs_gpio);
        return err;
    }
    if (s_disable_gpio_ >= 0) {
        pulse_disable_latch_mode();   // commit MODE = PH/EN into bridge logic
    } else {
        ESP_LOGW(TAG, "CS=GPIO%d  no shared DISABLE configured — MODE bits "
                      "will NOT take effect; chip stays in power-up default",
                 cfg_.cs_gpio);
    }

    // IC2: OCP latched, OCP retry 4ms, TSD retry, OTW reported, ITRIP not
    // reported — startup inrush trips ITRIP and latches the fault LED,
    // which is just visual noise once we know it's happening. OTW IS
    // reported: the control loop stops and lets the chip cool on the
    // warning instead of riding into thermal shutdown (TSD) mid-move.
    const uint8_t ic2_val = ITRIP_NOT_REP | TSD_MODE_RETRY | OTW_REP_ON
                          | OCP_T_RETRY_4MS
                          | static_cast<uint8_t>(OcpMode::LATCHED);
    err = write_register_verified(drv_reg::IC2_CONTROL, ic2_val);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "CS=GPIO%d  IC2 verify failed", cfg_.cs_gpio);
        return err;
    }

    // IC3: unlock IC1 (so further IC1 writes stick), enable both half-bridges,
    // hold PH_IN1/PH_IN2 low (motor coasted). enable_outputs(false) before
    // operation if you need to ensure no inrush.
    const uint8_t ic3_val = UNLOCK_IC1 | OUT1_EN | OUT2_EN | PH_IN1_DIS | PH_IN2_DIS;
    err = write_register_verified(drv_reg::IC3_CONTROL, ic3_val);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "CS=GPIO%d  IC3 verify failed", cfg_.cs_gpio);
        return err;
    }

    // IC4: enable ITRIP at requested level. (Earlier we tried to enable
    // EN_OLP open-load detection but the chip didn't accept bit 7 —
    // verify wrote 0x94, read back 0x14. The DRV8873S OL detection
    // probably needs an unlock sequence we don't have. Leave OL off.)
    const uint8_t itrip_bits = static_cast<uint8_t>(static_cast<uint8_t>(itrip) << 2);
    const uint8_t ic4_val = itrip_bits | EN_ITRIP;
    err = write_register_verified(drv_reg::IC4_CONTROL, ic4_val);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "CS=GPIO%d  IC4 verify failed", cfg_.cs_gpio);
        return err;
    }

    // Clear any latched fault that was carried over from a previous power-up
    // (e.g. an inrush ITRIP event from before this firmware boot).
    clear_fault();

    ESP_LOGI(TAG, "CS=GPIO%d  config OK: PH/EN, ITRIP lvl=%d, OCP latched, TSD retry",
             cfg_.cs_gpio, static_cast<int>(itrip));
    return ESP_OK;
}

esp_err_t Drv8873::set_itrip_level(ItripLevel level) {
    uint8_t cur = 0;
    esp_err_t err = read_register(drv_reg::IC4_CONTROL, &cur);
    if (err != ESP_OK) return err;
    err = read_register(drv_reg::IC4_CONTROL, &cur);    // double read, see write_register_verified
    if (err != ESP_OK) return err;

    cur = (cur & ~static_cast<uint8_t>(0x0C))
        | static_cast<uint8_t>(static_cast<uint8_t>(level) << 2);
    return write_register_verified(drv_reg::IC4_CONTROL, cur);
}

esp_err_t Drv8873::set_ocp_mode(OcpMode mode) {
    uint8_t cur = 0;
    esp_err_t err = read_register(drv_reg::IC2_CONTROL, &cur);
    if (err != ESP_OK) return err;
    err = read_register(drv_reg::IC2_CONTROL, &cur);
    if (err != ESP_OK) return err;

    cur = (cur & ~static_cast<uint8_t>(0x03)) | static_cast<uint8_t>(mode);
    return write_register_verified(drv_reg::IC2_CONTROL, cur);
}

esp_err_t Drv8873::enable_outputs(bool en) {
    uint8_t cur = 0;
    esp_err_t err = read_register(drv_reg::IC3_CONTROL, &cur);
    if (err != ESP_OK) return err;
    err = read_register(drv_reg::IC3_CONTROL, &cur);
    if (err != ESP_OK) return err;

    if (en) {
        cur = (cur & ~static_cast<uint8_t>(0x0C));            // OUT1/OUT2 EN (active low bits)
    } else {
        cur = cur | ic3::OUT1_DIS | ic3::OUT2_DIS;
    }
    return write_register_verified(drv_reg::IC3_CONTROL, cur);
}

esp_err_t Drv8873::read_fault(Fault& out) {
    uint8_t status = 0;
    uint8_t data   = 0;
    esp_err_t err = read_register(drv_reg::FAULT_STATUS, &data, &status);
    if (err != ESP_OK) return err;
    // Second read: the first frame returned data clocked in *during* our
    // command frame. The chip latches the requested register's value into
    // the next response, so we do one more read to get FAULT_STATUS itself.
    err = read_register(drv_reg::FAULT_STATUS, &data, &status);
    if (err != ESP_OK) return err;

    const uint16_t sdo = (static_cast<uint16_t>(status) << 8) | data;
    out = decode_sdo(sdo);
    return ESP_OK;
}

esp_err_t Drv8873::spi_motor_cmd(SpiCmd cmd) {
    return write_register(drv_reg::IC3_CONTROL, static_cast<uint8_t>(cmd));
}

esp_err_t Drv8873::clear_fault() {
    uint8_t cur = 0;
    esp_err_t err = read_register(drv_reg::IC3_CONTROL, &cur);
    if (err != ESP_OK) return err;
    err = read_register(drv_reg::IC3_CONTROL, &cur);
    if (err != ESP_OK) return err;

    // CLR_FLT is a one-shot pulse: write 1, the chip clears latched faults
    // and the bit auto-clears in IC3 on the next internal cycle. We don't
    // verify the readback because the bit returns to 0 immediately.
    return write_register(drv_reg::IC3_CONTROL, cur | ic3::CLR_FLT);
}

}  // namespace hat

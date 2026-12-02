// Fake driver + platform model for the simulators. See sim_driver.c.

#pragma once

#include "lvgl.h"
#include "ui/state/ui_state.h"

// Install the UI event handler, seed ui_state with demo data and start the
// motion timer. Call after ui_init().
void sim_driver_init(void);

// Put the fake desk into its out-of-the-box state: not calibrated, no network,
// soft limits never set, nothing skipped. The setup guide then offers itself.
void sim_driver_factory_reset(void);

// What is connected to the fake driver's light outputs (as if the setting
// was changed from the console or MQTT). The light goes off.
void sim_driver_set_light_type(ui_light_type_t type);

// Light modes the fake driver offers (bit n = ui_light_mode_t n). Manual is
// always there; the start state has nothing else, like the real driver.
void sim_driver_set_light_modes(uint8_t modes);

// Pretend the phone finished the Wi-Fi pairing.
void sim_driver_wifi_joined(void);

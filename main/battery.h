#pragma once

// Battery sense for the AIPI Lite: GPIO2 / ADC1_CH1 through the board divider.
// Returns false until the first averaged reading is ready.
bool BatteryInit();
void BatteryPoll();
bool BatteryReady();
int BatteryPercent();
bool BatteryCharging();

// One-shot flags. Each stays true until BatteryClearAlert consumes it.
bool BatteryTakeLowAlert();
bool BatteryTakeCriticalAlert();

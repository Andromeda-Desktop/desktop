#pragma once

#include "config/feature_settings.h"
#include "dbus/bluetooth/bluetooth_settings.h"

// How [bluetooth] is stored: for the store's list of features. Code that only reads the settings includes
// bluetooth_settings.h.
[[nodiscard]] const andromeda::config::schema::Schema<BluetoothConfig>& bluetoothSettingsSchema();
[[nodiscard]] const andromeda::config::FeatureSettings& bluetoothFeatureSettings();

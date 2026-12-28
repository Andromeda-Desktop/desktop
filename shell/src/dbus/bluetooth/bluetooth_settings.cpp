#include "dbus/bluetooth/bluetooth_settings.h"

#include "config/config_types.h"
#include "dbus/bluetooth/bluetooth_settings_schema.h"

using namespace andromeda::config::schema;

const BluetoothConfig& bluetoothSettings(const Config& config) { return config.features.get<BluetoothConfig>(); }

const Schema<BluetoothConfig>& bluetoothSettingsSchema() {
  static const Schema<BluetoothConfig> s = {
      field(
          &BluetoothConfig::connectWhenEnabled, "connect_when_enabled",
          RowSpec{
              .section = "services",
              .group = "bluetooth",
              .label = "services.bluetooth-connect-when-enabled",
              .tags = "bluetooth reconnect connect trusted paired devices startup resume",
          }
      ),
      field(
          &BluetoothConfig::connectionNotifications, "connection_notifications",
          RowSpec{
              .section = "services",
              .group = "bluetooth",
              .label = "services.bluetooth-connection-notifications",
              .tags = "bluetooth device connect disconnect notification",
          }
      ),
  };
  return s;
}

const andromeda::config::FeatureSettings& bluetoothFeatureSettings() {
  static const andromeda::config::FeatureSettings feature = andromeda::config::declareSettings<BluetoothConfig>(
      andromeda::config::RootPlace::AfterStore, "bluetooth", bluetoothSettingsSchema()
  );
  return feature;
}

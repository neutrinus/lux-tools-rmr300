#include "snk_mower.h"
#include "protocol.h"
#include "esphome/core/log.h"
#include "esphome/core/helpers.h"
#include <cstring>
#include <esp_ota_ops.h>

namespace esphome {
namespace snk_mower {

static const char *const TAG = "snk_mower";

// ── PIN change ────────────────────────────────────────────────
// Same frames as the settings menu of the original firmware
// (captures/06-settings-all): setting mode, old PIN, new PIN, apply. U13 acks
// the old and the new PIN with 0x33000009 / 0x33000010 {"result":true}.

static bool valid_pin(const std::string &pin) {
  if (pin.size() != 4)
    return false;
  for (char c : pin)
    if (c < '0' || c > '9')
      return false;
  return true;
}

void SnkMower::load_stored_pin() {
  pin_pref_ = global_preferences->make_preference<StoredPin>(fnv1_hash("snk_mower_pin"));
  StoredPin stored{};
  if (!pin_pref_.load(&stored))
    return;
  stored.config_pin[4] = stored.pin[4] = 0;
  // The stored PIN only replaces the configured one it was changed from: once
  // the configuration carries a new PIN, the configuration wins again.
  if (config_pin_ == stored.config_pin && valid_pin(stored.pin)) {
    if (!config_pin_.empty())
      ESP_LOGW(TAG, "Using the PIN set by change_pin(); put it in the configuration (pin:) as well");
    pin_ = stored.pin;
  }
}

void SnkMower::store_pin(const std::string &pin) {
  StoredPin stored{};
  strncpy(stored.config_pin, config_pin_.c_str(), 4);
  strncpy(stored.pin, pin.c_str(), 4);
  pin_pref_.save(&stored);
  global_preferences->sync();
}

void SnkMower::set_pin(const std::string &pin) {
  if (!valid_pin(pin)) {
    pin_change_finish("pin: failed (a PIN is 4 digits)");
    return;
  }
  ESP_LOGI(TAG, "PIN set");
  store_pin(pin);
  pin_ = pin;
  // Answer a pending lock request with it.
  pin_retries_ = 0;
  if (current_state_ == MowerState::LOCKED)
    pin_sent_ = false;
}

void SnkMower::change_pin(const std::string &old_pin, const std::string &new_pin) {
  if (!valid_pin(old_pin) || !valid_pin(new_pin)) {
    pin_change_finish("pin: failed (a PIN is 4 digits)");
    return;
  }
  if (link_ != Link::UP) {
    pin_change_finish("pin: failed (no link to the mainboard)");
    return;
  }
  if (pin_change_ != PinChange::IDLE) {
    ESP_LOGW(TAG, "PIN change already running");
    return;
  }
  ESP_LOGI(TAG, "PIN change: entering setting mode");
  pin_change_old_ = old_pin;
  pin_change_new_ = new_pin;
  pin_change_ = PinChange::WAIT_OLD_ACK;
  send_cmd(proto::ESP_SETTING_MODE);
  set_timeout("pin_change_old", 300, [this]() {
    JsonDocument doc;
    doc["cmd"] = proto::ESP_SET_PIN_OLD;
    doc["old"] = atoi(pin_change_old_.c_str());
    send_json(doc);
  });
  set_timeout("pin_change", PIN_CHANGE_TIMEOUT_MS, [this]() {
    if (pin_change_ == PinChange::IDLE)
      return;
    send_cmd(proto::ESP_SETTING_APPLY);  // leave setting mode
    pin_change_finish("pin: failed (no answer from the mainboard)");
  });
}

void SnkMower::handle_pin_change_ack(uint32_t cmd, bool result) {
  if (cmd == proto::MB_SET_PIN_OLD_ACK && pin_change_ == PinChange::WAIT_OLD_ACK) {
    if (!result) {
      send_cmd(proto::ESP_SETTING_APPLY);
      pin_change_finish("pin: failed (old PIN rejected)");
      return;
    }
    pin_change_ = PinChange::WAIT_NEW_ACK;
    JsonDocument doc;
    doc["cmd"] = proto::ESP_SET_PIN_NEW;
    doc["pwd"] = atoi(pin_change_new_.c_str());
    send_json(doc);
    return;
  }
  if (cmd == proto::MB_SET_PIN_NEW_ACK && pin_change_ == PinChange::WAIT_NEW_ACK) {
    send_cmd(proto::ESP_SETTING_APPLY);
    if (!result) {
      pin_change_finish("pin: failed (new PIN rejected)");
      return;
    }
    // Keep the new PIN across restarts until the configuration has it too;
    // otherwise the next boot would send the old one and lock the mower.
    store_pin(pin_change_new_);
    pin_ = pin_change_new_;
    pin_change_finish("pin: ok");
  }
}

void SnkMower::pin_change_finish(const char *result) {
  ESP_LOGI(TAG, "PIN change result: %s", result);
  pin_change_ = PinChange::IDLE;
  pin_change_old_.clear();
  pin_change_new_.clear();
  cancel_timeout("pin_change");
  cancel_timeout("pin_change_old");
  if (command_result_sensor_)
    command_result_sensor_->publish_state(result);
}

// ── Multi-zone start points ───────────────────────────────────
// Written with 0x30000018 and read back with 0x300000A8 -> 0x330000A8. The
// write was found in the U13 dispatcher; the meaning of the fields is
// inferred from their names (docs/protocol.md).
static const char *const ZONE_POS_KEYS[] = {"mul_z1", "mul_z2", "mul_z3", "mul_z4"};
static const char *const ZONE_SHARE_KEYS[] = {"per_z1", "per_z2", "per_z3", "per_z4"};
static const char *const ZONE_METER_KEYS[] = {"meter_z1", "meter_z2", "meter_z3", "meter_z4"};

void SnkMower::handle_zones(const JsonDocument &doc) {
  zones_.known = true;
  if (doc["mul_en"].is<bool>())
    zones_.enable = doc["mul_en"];
  if (doc["mul_auto"].is<bool>())
    zones_.automatic = doc["mul_auto"];
  if (doc["meter_en"].is<int>())
    zones_.meter_en = doc["meter_en"];
  for (int i = 0; i < 4; i++) {
    if (doc[ZONE_POS_KEYS[i]].is<int>())
      zones_.pos[i] = doc[ZONE_POS_KEYS[i]];
    if (doc[ZONE_SHARE_KEYS[i]].is<int>())
      zones_.share[i] = doc[ZONE_SHARE_KEYS[i]];
    if (doc[ZONE_METER_KEYS[i]].is<int>())
      zones_.meter[i] = doc[ZONE_METER_KEYS[i]];
  }
  if (zones_sensor_ == nullptr)
    return;
  // "on: 0%/50, 50%/50, 0%/50, 50%/50" = position along the wire / share of departures
  char buf[80];
  snprintf(buf, sizeof(buf), "%s%s: %d%%/%d, %d%%/%d, %d%%/%d, %d%%/%d", zones_.enable ? "on" : "off",
           zones_.automatic ? " (auto)" : "", zones_.pos[0], zones_.share[0], zones_.pos[1], zones_.share[1],
           zones_.pos[2], zones_.share[2], zones_.pos[3], zones_.share[3]);
  if (!zones_sensor_->has_state() || zones_sensor_->state != buf)
    zones_sensor_->publish_state(buf);
}

void SnkMower::set_zones(bool enable, int pos1, int pos2, int pos3, int pos4, int share1, int share2, int share3,
                         int share4) {
  auto fail = [this](const char *why) {
    ESP_LOGW(TAG, "%s", why);
    if (command_result_sensor_)
      command_result_sensor_->publish_state(why);
  };
  const int pos[4] = {pos1, pos2, pos3, pos4};
  const int share[4] = {share1, share2, share3, share4};
  for (int i = 0; i < 4; i++) {
    if (pos[i] < 0 || pos[i] > 100 || share[i] < 0 || share[i] > 100) {
      fail("zones: failed (positions and shares are 0 to 100)");
      return;
    }
  }
  if (link_ != Link::UP) {
    fail("zones: failed (no link to the mainboard)");
    return;
  }
  zones_wanted_ = zones_;
  zones_wanted_.enable = enable;
  zones_wanted_.automatic = false;
  JsonDocument doc;
  doc["cmd"] = proto::ESP_SET_ZONES;
  doc["mul_en"] = enable;
  doc["mul_auto"] = false;
  for (int i = 0; i < 4; i++) {
    zones_wanted_.pos[i] = pos[i];
    zones_wanted_.share[i] = share[i];
    doc[ZONE_POS_KEYS[i]] = pos[i];
  }
  doc["meter_en"] = zones_.meter_en;
  for (int i = 0; i < 4; i++)
    doc[ZONE_METER_KEYS[i]] = zones_.meter[i];
  for (int i = 0; i < 4; i++)
    doc[ZONE_SHARE_KEYS[i]] = share[i];
  // U13 drops frames longer than 256 bytes ("&" + JSON + CRC + "#").
  if (measureJson(doc) + 3 > 256) {
    fail("zones: failed (frame too long)");
    return;
  }
  ESP_LOGI(TAG, "Setting the multi-zone start points");
  send_json(doc);
  zones_pending_ = true;
  // Read back what the mower took, then compare.
  set_timeout("zones_query", 500, [this]() { send_cmd(proto::ESP_GET_ZONES); });
  set_timeout("zones_result", 3000, [this]() {
    if (!zones_pending_)
      return;
    zones_pending_ = false;
    bool ok = zones_.known && zones_.enable == zones_wanted_.enable && zones_.automatic == zones_wanted_.automatic;
    for (int i = 0; i < 4 && ok; i++)
      ok = zones_.pos[i] == zones_wanted_.pos[i] && zones_.share[i] == zones_wanted_.share[i];
    const char *result = ok ? "zones: ok" : "zones: failed (the mower reports other values)";
    ESP_LOGI(TAG, "%s", result);
    if (command_result_sensor_)
      command_result_sensor_->publish_state(result);
  });
}

// ── OTA rollback ──────────────────────────────────────────────
// After an update only the ESP restarts; U13 keeps running and would not
// notice a firmware with a broken link for ~20 min. At the next power-on such
// a firmware misses the handshake, U13 cuts the power after ~16 s, and no
// further update is possible. So a firmware that is still waiting to be
// confirmed (bootloader with rollback support) goes back to the previous one
// if U13 has not answered within ROLLBACK_AFTER_MS. The confirmation itself is
// done in the YAML with safe_mode.mark_successful once link_verified() is true.
void SnkMower::rollback_loop(uint32_t now) {
  if (rollback_checked_ || link_verified_ || now < ROLLBACK_AFTER_MS)
    return;
  rollback_checked_ = true;
  esp_ota_img_states_t state;
  const esp_partition_t *running = esp_ota_get_running_partition();
  if (running == nullptr || esp_ota_get_state_partition(running, &state) != ESP_OK ||
      state != ESP_OTA_IMG_PENDING_VERIFY) {
    ESP_LOGW(TAG, "No answer from the mainboard %u s after boot", (unsigned) (now / 1000));
    return;
  }
  ESP_LOGE(TAG, "New firmware got no answer from the mainboard: rolling back");
  esp_ota_mark_app_invalid_rollback_and_reboot();
}

// ── Error codes ───────────────────────────────────────────────
// U13 reports a bitmask. Names follow the list of the Sunseeker "old model"
// app; the E-codes are the ones the manual lists. Only 16 = E11 was seen on
// the original display, the other E-codes are matched by meaning.
struct ErrorInfo {
  uint32_t bit;
  const char *code;  // as on the display, nullptr = "EE"
  const char *text;
};

static const ErrorInfo ERRORS[] = {
    {1u << 0, "E6", "Rolled over"},
    {1u << 1, "E4", "Trapped / obstacle sensor"},
    {1u << 2, "E5", "Lifted"},
    {1u << 3, "E8", "Docking failed"},
    {1u << 4, "E11", "No boundary signal"},
    {1u << 5, "E1", "Outside the working area"},
    {1u << 6, nullptr, "Sensor time-out"},
    {1u << 7, nullptr, "Battery voltage too high"},
    {1u << 8, nullptr, "Battery voltage too low"},
    {1u << 9, nullptr, "Battery error"},
    {1u << 10, nullptr, "Boundary wire not connected"},
    {1u << 11, nullptr, "Time-out along the wire"},
    {1u << 12, nullptr, "No signal"},
    {1u << 13, nullptr, "Over current"},
    {1u << 14, nullptr, "Over current time-out"},
    {1u << 15, nullptr, "Battery communication error"},
    {1u << 16, nullptr, "Over voltage"},
    {1u << 17, nullptr, "Charging time-out"},
    {1u << 18, nullptr, "Charging current too low"},
    {1u << 19, "E2", "Wheel motor blocked"},
    {1u << 20, "E3", "Blade blocked"},
    {1u << 21, "E7", "Slope too steep"},
    {1u << 22, nullptr, "Display board link lost"},
    {1u << 23, nullptr, "Boundary error"},
    {1u << 24, nullptr, "Battery 2 voltage too high"},
    {1u << 25, nullptr, "Battery 2 voltage too low"},
    {1u << 26, nullptr, "Ultrasonic sensor error"},
    {1u << 27, nullptr, "Hardware module error"},
};

const char *SnkMower::error_display_code(int error) {
  if (error == 3)
    return "E14";
  for (const auto &e : ERRORS)
    if ((uint32_t) error & e.bit)
      return e.code != nullptr ? e.code : "EE";
  return "EE";
}

std::string SnkMower::error_text(int error) {
  if (error == 0)
    return "No error";
  if (error == 3)
    return "Working area too large (E14)";
  std::string out;
  uint32_t left = (uint32_t) error;
  for (const auto &e : ERRORS) {
    if (!(left & e.bit))
      continue;
    left &= ~e.bit;
    if (!out.empty())
      out += ", ";
    out += e.text;
    if (e.code != nullptr)
      out += std::string(" (") + e.code + ")";
  }
  if (left != 0 || out.empty()) {
    if (!out.empty())
      out += ", ";
    out += "Unknown error " + to_string(error);
  }
  return out;
}

void SnkMower::publish_error(int error) {
  if (error_code_sensor_ && (!error_code_sensor_->has_state() || error_code_sensor_->state != error))
    error_code_sensor_->publish_state(error);
  if (error_text_sensor_ == nullptr)
    return;
  std::string text = error_text(error);
  if (!error_text_sensor_->has_state() || error_text_sensor_->state != text)
    error_text_sensor_->publish_state(text);
}

}  // namespace snk_mower
}  // namespace esphome

#pragma once

#include "esphome/core/component.h"
#include "esphome/components/binary_sensor/binary_sensor.h"
#include "esphome/components/light/light_output.h"
#include "esphome/components/light/light_state.h"
#include "esphome/components/sensor/sensor.h"

#include "swim.h"

namespace esphome {
namespace stm8_dimmer {

// Facts about the stock "EN1427" STM8S003 CC-driver firmware (see
// stm8s003_annotated.asm header). All values are big-endian 16-bit.
static constexpr uint32_t ADDR_TARGET_LEVEL = 0x002C;   // 0 = off, 110..2500
static constexpr uint32_t ADDR_CURRENT_LEVEL = 0x0030;  // fades toward target
static constexpr uint32_t ADDR_DIP_VALUE = 0x0038;      // 0..15
static constexpr uint32_t ADDR_SWIM_CSR = 0x7F80;
static constexpr uint32_t ADDR_RESET_VECTOR = 0x8000;
static constexpr uint8_t EXPECTED_RESET_VECTOR[4] = {0x82, 0x00, 0x93, 0x79};
static constexpr uint16_t LEVEL_MIN = 110;
static constexpr uint16_t LEVEL_MAX = 2500;
static constexpr uint8_t DIP_CALIBRATION = 15;

class Stm8DimmerLight;

class Stm8Dimmer : public PollingComponent {
 public:
  void set_pin(uint8_t pin) { this->pin_ = pin; }
  void set_short_pulse_ns(uint32_t ns) { this->short_pulse_ns_ = ns; }
  void set_swim_csr(int csr) { this->swim_csr_ = csr; }
  void set_light(Stm8DimmerLight *light) { this->light_ = light; }
  void set_target_level_sensor(sensor::Sensor *s) { this->target_level_sensor_ = s; }
  void set_current_level_sensor(sensor::Sensor *s) { this->current_level_sensor_ = s; }
  void set_dip_switch_sensor(sensor::Sensor *s) { this->dip_switch_sensor_ = s; }
  void set_connected_binary_sensor(binary_sensor::BinarySensor *s) { this->connected_binary_sensor_ = s; }

  void setup() override;
  void update() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::HARDWARE; }

  // Called by the light. Returns false if the level was not written.
  bool request_level(uint16_t level);
  // True once the real device state has been read at least once.
  bool is_synced() const { return this->synced_; }

 protected:
  bool connect_();
  void set_connected_(bool connected);
  void note_failure_(const char *what, int status);
  int transfer_(bool write, uint32_t addr, uint8_t *data, size_t len);

  Swim swim_;
  uint8_t pin_{0};
  uint32_t short_pulse_ns_{330};
  int swim_csr_{-1};
  Stm8DimmerLight *light_{nullptr};
  sensor::Sensor *target_level_sensor_{nullptr};
  sensor::Sensor *current_level_sensor_{nullptr};
  sensor::Sensor *dip_switch_sensor_{nullptr};
  binary_sensor::BinarySensor *connected_binary_sensor_{nullptr};

  bool connected_{false};
  bool firmware_ok_{false};
  bool synced_{false};
  uint8_t failures_{0};
  uint16_t target_{0};
  uint32_t last_logged_state_{0xFFFFFFFF};
  uint8_t dip_{0};
  int last_sync_ns_{0};
};

class Stm8DimmerLight : public light::LightOutput {
 public:
  void set_parent(Stm8Dimmer *parent) { this->parent_ = parent; }
  light::LightTraits get_traits() override;
  void setup_state(light::LightState *state) override { this->state_ = state; }
  void write_state(light::LightState *state) override;
  // Reflect a level read from the device (e.g. changed by the push button).
  void publish_level(uint16_t level);

  static uint16_t brightness_to_level(float brightness);
  static float level_to_brightness(uint16_t level);

 protected:
  Stm8Dimmer *parent_{nullptr};
  light::LightState *state_{nullptr};
};

}  // namespace stm8_dimmer
}  // namespace esphome

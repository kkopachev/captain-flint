#include "stm8_dimmer.h"

#include <cmath>
#include <cstring>

#include "esphome/core/log.h"

namespace esphome {
namespace stm8_dimmer {

static const char *const TAG = "stm8_dimmer";
static constexpr uint8_t MAX_FAILURES = 3;

static void publish_if_changed(sensor::Sensor *sensor, float value) {
  if (sensor != nullptr && (!sensor->has_state() || sensor->get_raw_state() != value))
    sensor->publish_state(value);
}

void Stm8Dimmer::setup() {
  this->swim_.init(this->pin_, this->short_pulse_ns_);
  this->set_connected_(false);
  this->connect_();
}

void Stm8Dimmer::set_connected_(bool connected) {
  this->connected_ = connected;
  if (this->connected_binary_sensor_ != nullptr)
    this->connected_binary_sensor_->publish_state(connected);
}

// One transfer, and if it fails, a SWIM communication reset (re-syncs both
// sides without touching the CPU) and a second try. Single glitches then never
// reach the error counter. Writes are safe to repeat: same bytes, same address.
int Stm8Dimmer::transfer_(bool write, uint32_t addr, uint8_t *data, size_t len) {
  int r = write ? this->swim_.write(addr, data, len) : this->swim_.read(addr, data, len);
  if (r == SWIM_OK)
    return r;
  const int first = r;
  const int stage = this->swim_.fail_stage();
  const int reset = this->swim_.line_reset();
  if (reset >= 0)
    r = write ? this->swim_.write(addr, data, len) : this->swim_.read(addr, data, len);
  if (r == SWIM_OK) {
    ESP_LOGD(TAG, "%s 0x%04X glitch at stage %d (%s), recovered after line reset", write ? "Write" : "Read",
             (unsigned) addr, stage, Swim::status_str(first));
  } else {
    ESP_LOGW(TAG, "%s 0x%04X failed at stage %d (%s), retry: %s", write ? "Write" : "Read", (unsigned) addr, stage,
             Swim::status_str(first), reset < 0 ? "line reset failed" : Swim::status_str(r));
  }
  return reset < 0 ? reset : r;
}

void Stm8Dimmer::note_failure_(const char *what, int status) {
  ESP_LOGW(TAG, "%s failed: %s (%d)", what, Swim::status_str(status), status);
  if (++this->failures_ >= MAX_FAILURES) {
    ESP_LOGW(TAG, "Too many errors, re-attaching SWIM");
    this->set_connected_(false);
  }
}

// Attach to the running target WITHOUT resetting it: try a SWIM line reset
// (works if SWIM is already active), else the full entry sequence.
bool Stm8Dimmer::connect_() {
  int r = this->swim_.line_reset();
  if (r < 0) {
    ESP_LOGV(TAG, "Line reset: %s (rise %d ns, pulse %d ns)", Swim::status_str(r), this->swim_.last_rise_ns(),
             this->swim_.last_pulse_ns());
    r = this->swim_.entry();
  }
  if (r < 0) {
    ESP_LOGD(TAG, "SWIM attach failed: %s (rise %d ns, pulse %d ns)", Swim::status_str(r),
             this->swim_.last_rise_ns(), this->swim_.last_pulse_ns());
    return false;
  }
  this->last_sync_ns_ = r;

  if (this->swim_csr_ >= 0) {
    const uint8_t csr = (uint8_t) this->swim_csr_;
    const int w = this->swim_.write(ADDR_SWIM_CSR, &csr, 1);
    if (w < 0) {
      ESP_LOGW(TAG, "Writing SWIM_CSR failed at stage %d: %s", this->swim_.fail_stage(), Swim::status_str(w));
      return false;
    }
  }

  uint8_t vec[4];
  r = this->swim_.read(ADDR_RESET_VECTOR, vec, sizeof(vec));
  if (r < 0) {
    ESP_LOGW(TAG, "SWIM attached (sync %d ns, rise %d ns) but reading flash failed at stage %d: %s",
             this->last_sync_ns_, this->swim_.last_rise_ns(), this->swim_.fail_stage(), Swim::status_str(r));
    return false;
  }
  this->firmware_ok_ = memcmp(vec, EXPECTED_RESET_VECTOR, sizeof(vec)) == 0;
  if (!this->firmware_ok_) {
    ESP_LOGE(TAG, "Unexpected firmware (reset vector %02X %02X %02X %02X) - writes disabled", vec[0], vec[1],
             vec[2], vec[3]);
  }
  ESP_LOGI(TAG, "SWIM attached, sync pulse %d ns", this->last_sync_ns_);
  this->failures_ = 0;
  this->set_connected_(true);
  return true;
}

void Stm8Dimmer::update() {
  if (!this->connected_ && !this->connect_())
    return;

  uint8_t buf[6];
  int r = this->transfer_(false, ADDR_TARGET_LEVEL, buf, sizeof(buf));  // $2c..$31
  uint8_t dip = 0;
  if (r == SWIM_OK)
    r = this->transfer_(false, ADDR_DIP_VALUE, &dip, 1);
  if (r != SWIM_OK) {
    this->note_failure_("Read", r);
    return;
  }

  const uint16_t target = (uint16_t) (buf[0] << 8 | buf[1]);
  const uint16_t current = (uint16_t) (buf[4] << 8 | buf[5]);
  if ((target != 0 && (target < LEVEL_MIN || target > LEVEL_MAX)) || current > LEVEL_MAX || dip > 15) {
    // A corrupted read or a different firmware: never act on it.
    ESP_LOGW(TAG, "Implausible state target=%u current=%u dip=%u", target, current, dip);
    this->note_failure_("Plausibility check", SWIM_ERR_PARITY);
    return;
  }
  this->failures_ = 0;
  this->dip_ = dip;
  const uint32_t key = (uint32_t) target << 16 ^ (uint32_t) current << 4 ^ dip;
  if (key != this->last_logged_state_) {
    this->last_logged_state_ = key;
    ESP_LOGD(TAG, "STM8 state: target=%u current=%u dip=%u", target, current, dip);
  }

  // Publish only changes: polling every 500 ms would otherwise send ~500k
  // identical states a day into Home Assistant's history.
  publish_if_changed(this->target_level_sensor_, target);
  publish_if_changed(this->current_level_sensor_, current);
  publish_if_changed(this->dip_switch_sensor_, dip);

  if (!this->synced_ || target != this->target_) {
    this->target_ = target;
    this->synced_ = true;
    if (this->light_ != nullptr)
      this->light_->publish_level(target);
  }
}

bool Stm8Dimmer::request_level(uint16_t level) {
  // Before the first successful read we do not know the real state; ignore the
  // light's restore/initial state so an ESP reboot never changes the lamp.
  if (!this->synced_)
    return false;
  if (level == this->target_)
    return true;
  if (!this->connected_) {
    ESP_LOGW(TAG, "Not connected, ignoring level %u", level);
    return false;
  }
  if (!this->firmware_ok_) {
    ESP_LOGW(TAG, "Unrecognized firmware, refusing to write");
    return false;
  }
  if (this->dip_ == DIP_CALIBRATION) {
    ESP_LOGW(TAG, "DIP switches are in calibration mode (15), refusing to write");
    return false;
  }
  uint8_t data[2] = {(uint8_t) (level >> 8), (uint8_t) level};
  const int r = this->transfer_(true, ADDR_TARGET_LEVEL, data, sizeof(data));
  if (r != SWIM_OK) {
    // target_ is unchanged, so the next poll re-publishes the real state.
    this->note_failure_("Write", r);
    return false;
  }
  ESP_LOGD(TAG, "Target level -> %u", level);
  this->target_ = level;
  return true;
}

void Stm8Dimmer::dump_config() {
  ESP_LOGCONFIG(TAG, "STM8 CC dimmer (SWIM):");
  ESP_LOGCONFIG(TAG, "  SWIM GPIO: %u", this->pin_);
  ESP_LOGCONFIG(TAG, "  Short pulse: %u ns", (unsigned) this->short_pulse_ns_);
  ESP_LOGCONFIG(TAG, "  Pin reads: %s", this->swim_.fast_input() ? "dedicated GPIO (fast)" : "GPIO register");
  if (this->swim_csr_ >= 0)
    ESP_LOGCONFIG(TAG, "  SWIM_CSR: 0x%02X", this->swim_csr_);
  ESP_LOGCONFIG(TAG, "  Connected: %s, firmware recognized: %s", YESNO(this->connected_), YESNO(this->firmware_ok_));
  if (this->connected_)
    ESP_LOGCONFIG(TAG, "  Last sync pulse: %d ns (nominal 16000)", this->last_sync_ns_);
  LOG_UPDATE_INTERVAL(this);
  LOG_SENSOR("  ", "Target level", this->target_level_sensor_);
  LOG_SENSOR("  ", "Current level", this->current_level_sensor_);
  LOG_SENSOR("  ", "DIP switch", this->dip_switch_sensor_);
  LOG_BINARY_SENSOR("  ", "Connected", this->connected_binary_sensor_);
}

// ---------------------------------------------------------------- light ----

// Linear map; brightness never reaches 0 while on (ESPHome would treat that as off).
uint16_t Stm8DimmerLight::brightness_to_level(float brightness) {
  const long level = (LEVEL_MIN - 1) + lroundf(brightness * (LEVEL_MAX - LEVEL_MIN + 1));
  if (level < LEVEL_MIN)
    return LEVEL_MIN;
  if (level > LEVEL_MAX)
    return LEVEL_MAX;
  return (uint16_t) level;
}

float Stm8DimmerLight::level_to_brightness(uint16_t level) {
  return (float) (level - (LEVEL_MIN - 1)) / (float) (LEVEL_MAX - LEVEL_MIN + 1);
}

light::LightTraits Stm8DimmerLight::get_traits() {
  auto traits = light::LightTraits();
  traits.set_supported_color_modes({light::ColorMode::BRIGHTNESS});
  return traits;
}

void Stm8DimmerLight::write_state(light::LightState *state) {
  // Raw (non gamma-corrected) values: the STM8 firmware applies its own curve.
  const auto &v = state->current_values;
  const uint16_t level = v.is_on() ? brightness_to_level(v.get_brightness()) : 0;
  this->parent_->request_level(level);
}

void Stm8DimmerLight::publish_level(uint16_t level) {
  if (this->state_ == nullptr)
    return;
  auto call = this->state_->make_call();
  call.set_state(level != 0);
  if (level != 0)
    call.set_brightness(level_to_brightness(level));
  call.set_transition_length(0);
  call.perform();
}

}  // namespace stm8_dimmer
}  // namespace esphome

"""Control the stock STM8S003 CC LED driver firmware over SWIM (no firmware change)."""

from esphome import pins
import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.const import CONF_ID, CONF_PIN

CODEOWNERS = []
AUTO_LOAD = ["sensor", "binary_sensor", "light"]
MULTI_CONF = True

CONF_STM8_DIMMER_ID = "stm8_dimmer_id"
CONF_SHORT_PULSE = "short_pulse"
CONF_SWIM_CSR = "swim_csr"

stm8_dimmer_ns = cg.esphome_ns.namespace("stm8_dimmer")
Stm8Dimmer = stm8_dimmer_ns.class_("Stm8Dimmer", cg.PollingComponent)


def _validate_pin(value):
    value = pins.internal_gpio_output_pin_number(value)
    if value >= 32:
        raise cv.Invalid("SWIM pin must be GPIO0..GPIO31")
    return value


CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(Stm8Dimmer),
            cv.Required(CONF_PIN): _validate_pin,
            # Width of the short (nominally 2 x 125 ns) part of a SWIM bit.
            # Tune with a logic analyzer if you get NACK / parity errors.
            cv.Optional(CONF_SHORT_PULSE, default="330ns"): cv.All(
                cv.positive_time_period_nanoseconds,
                cv.Range(min=cv.TimePeriod(nanoseconds=200), max=cv.TimePeriod(nanoseconds=600)),
            ),
            # Value written to SWIM_CSR (0x7F80) after attaching. 0x20 sets
            # SWIM_DM: without it the target ACKs read commands but never
            # sends the data (verified on the bench). It does not stall the
            # CPU. 0xA0 (what stm8flash uses) also masks the target's internal
            # resets (watchdog) while attached, so it is not the default.
            cv.Optional(CONF_SWIM_CSR, default=0x20): cv.hex_uint8_t,
        }
    ).extend(cv.polling_component_schema("500ms")),
    cv.only_on_esp32,
)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_pin(config[CONF_PIN]))
    cg.add(var.set_short_pulse_ns(config[CONF_SHORT_PULSE].total_nanoseconds))
    cg.add(var.set_swim_csr(config[CONF_SWIM_CSR]))

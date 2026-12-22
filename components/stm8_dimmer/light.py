import esphome.codegen as cg
from esphome.components import light
import esphome.config_validation as cv
from esphome.const import CONF_DEFAULT_TRANSITION_LENGTH, CONF_OUTPUT_ID

from . import CONF_STM8_DIMMER_ID, Stm8Dimmer, stm8_dimmer_ns

DEPENDENCIES = ["stm8_dimmer"]

Stm8DimmerLight = stm8_dimmer_ns.class_("Stm8DimmerLight", light.LightOutput)

CONFIG_SCHEMA = light.BRIGHTNESS_ONLY_LIGHT_SCHEMA.extend(
    {
        cv.GenerateID(CONF_OUTPUT_ID): cv.declare_id(Stm8DimmerLight),
        cv.GenerateID(CONF_STM8_DIMMER_ID): cv.use_id(Stm8Dimmer),
        # The STM8 firmware already fades between levels.
        cv.Optional(
            CONF_DEFAULT_TRANSITION_LENGTH, default="0s"
        ): cv.positive_time_period_milliseconds,
    }
)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_OUTPUT_ID])
    await light.register_light(var, config)
    hub = await cg.get_variable(config[CONF_STM8_DIMMER_ID])
    cg.add(var.set_parent(hub))
    cg.add(hub.set_light(var))

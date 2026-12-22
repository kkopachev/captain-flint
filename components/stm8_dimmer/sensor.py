import esphome.codegen as cg
from esphome.components import sensor
import esphome.config_validation as cv
from esphome.const import ENTITY_CATEGORY_DIAGNOSTIC, STATE_CLASS_MEASUREMENT

from . import CONF_STM8_DIMMER_ID, Stm8Dimmer

DEPENDENCIES = ["stm8_dimmer"]

CONF_TARGET_LEVEL = "target_level"
CONF_CURRENT_LEVEL = "current_level"
CONF_DIP_SWITCH = "dip_switch"

_level_schema = sensor.sensor_schema(
    accuracy_decimals=0,
    state_class=STATE_CLASS_MEASUREMENT,
    icon="mdi:brightness-percent",
)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_STM8_DIMMER_ID): cv.use_id(Stm8Dimmer),
        cv.Optional(CONF_TARGET_LEVEL): _level_schema,
        cv.Optional(CONF_CURRENT_LEVEL): _level_schema,
        cv.Optional(CONF_DIP_SWITCH): sensor.sensor_schema(
            accuracy_decimals=0,
            icon="mdi:dip-switch",
            entity_category=ENTITY_CATEGORY_DIAGNOSTIC,
        ),
    }
)


async def to_code(config):
    hub = await cg.get_variable(config[CONF_STM8_DIMMER_ID])
    for key, setter in (
        (CONF_TARGET_LEVEL, hub.set_target_level_sensor),
        (CONF_CURRENT_LEVEL, hub.set_current_level_sensor),
        (CONF_DIP_SWITCH, hub.set_dip_switch_sensor),
    ):
        if key in config:
            sens = await sensor.new_sensor(config[key])
            cg.add(setter(sens))

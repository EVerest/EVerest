# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest

"""
EverestConfigAdjustmentStrategy that rewrites the `device` field in ISO 15118
modules (`hlc_device` in EvController) to use a specific network interface,
enabling parallel test execution.

Usage:
    @pytest.mark.everest_config_adaptions(NetworkIsolationStrategy("ev_test0"))
"""

from copy import deepcopy
from typing import Dict

from everest.testing.core_utils import EverestConfigAdjustmentStrategy

# ISO 15118 module types handled by this strategy, with the config key naming their network device
_DEVICE_KEYS = {"Ev15118": "device", "EvseV2G": "device", "Evse15118D20": "device", "EvController": "hlc_device"}
ISO15118_MODULE_TYPES = frozenset(_DEVICE_KEYS)


class NetworkIsolationStrategy(EverestConfigAdjustmentStrategy):
    """Rewrites `device` in ISO 15118 modules (`hlc_device` in EvController) to use a dedicated network interface.

    This enables multiple ISO 15118 test sessions to run in parallel by assigning
    each test to a separate virtual ethernet (veth) interface pair, avoiding port
    and multicast conflicts.

    Args:
        interface_name: The network interface the ISO 15118 modules use (e.g., "ev_test0").
    """

    def __init__(self, interface_name: str):
        self._interface_name = interface_name

    def adjust_everest_configuration(self, everest_config: Dict) -> Dict:
        adjusted_config = deepcopy(everest_config)

        active_modules = adjusted_config.get("active_modules", {})

        for module_def in active_modules.values():
            if module_def.get("module", "") not in ISO15118_MODULE_TYPES:
                continue

            config_module = module_def.get("config_module", {})
            key = _DEVICE_KEYS[module_def["module"]]
            if key in config_module:
                config_module[key] = self._interface_name

        return adjusted_config

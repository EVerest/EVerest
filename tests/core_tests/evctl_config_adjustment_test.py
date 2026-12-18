# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest

import json

import pytest
import yaml

from evctl_config_adjustment import EvControllerConfigAdjustment


@pytest.mark.parametrize("explicit_car", [False, True], ids=["manifest-default", "config-car"])
def test_dc_override_preserves_the_rest_of_the_car(explicit_car):
    manifest = yaml.safe_load(pytest.ev_controller_manifest.read_text())
    expected = json.loads(manifest["config"]["car"]["default"])
    module_config = {}
    if explicit_car:
        expected["battery"]["initial_soc_pct"] = 47
        module_config["car"] = json.dumps(expected)
    modules = {"ev_manager": {"config_module": module_config}, "iso15118_charger": {}}

    adjusted = EvControllerConfigAdjustment(overrides={"dc": {"target_current_a": 31}}).adjust_everest_configuration(
        {"active_modules": modules}
    )
    expected["dc"]["target_current_a"] = 31
    assert json.loads(adjusted["active_modules"]["ev_manager"]["config_module"]["car"]) == expected

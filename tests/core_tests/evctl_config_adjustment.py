#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest
"""Installation adjustments for the EvController SIL fixtures."""

import json
from copy import deepcopy
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Dict

import pytest
import yaml

from everest.testing.core_utils._configuration.everest_configuration_strategies.everest_configuration_strategy import (
    EverestConfigAdjustmentStrategy,
)

EVCTL_DC_SESSION = {"dc": {"target_current_a": 50}}


def installation_car(config):
    """Load the installation profile that EvController starts with."""
    profile = config.get("car")
    if profile is None:
        source_manifest = Path(__file__).resolve().parents[2] / "modules/EV/EvController/manifest.yaml"
        manifest_path = getattr(pytest, "ev_controller_manifest", source_manifest)
        manifest = yaml.safe_load(manifest_path.read_text())
        profile = manifest["config"]["car"]["default"]
    return json.loads(profile)


def update_car(config, **fields):
    car = installation_car(config)
    for key, value in fields.items():
        if isinstance(value, dict):
            car.setdefault(key, {}).update(value)
        else:
            car[key] = value
    config["car"] = json.dumps(car)


@dataclass
class EvControllerConfigAdjustment(EverestConfigAdjustmentStrategy):
    overrides: Dict[str, Any] = field(default_factory=dict)
    charger_overrides: Dict[str, Any] = field(default_factory=dict)

    def adjust_everest_configuration(self, config: Dict) -> Dict:
        adjusted = deepcopy(config)
        modules = adjusted["active_modules"]
        if self.overrides:
            update_car(modules["ev_manager"].setdefault("config_module", {}), **self.overrides)
        charger_config = modules["iso15118_charger"].setdefault("config_module", {})
        charger_config.pop("enable_nodered_interface", None)
        charger_config.update(self.charger_overrides)
        return adjusted

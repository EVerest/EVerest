# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest

"""Client for the manager's configuration management API (everest_api/<version>/configuration).

Topics and payloads per lib/everest/framework/src/management_api/configuration_api.cpp and
docs/source/reference/EVerest_API/configuration_API.yaml in everest-core. Unlike the lifecycle
status topic, the notification topics (active_slot, config_updates) are published QoS0 and NOT
retained: subscribe before the manager starts to see its boot-time active_slot notice.
"""

import json
import logging
import threading
import time
from typing import Callable, List, Optional, Tuple

import paho.mqtt.client as mqtt

from .mqtt_rpc import NoticeListener, perform_rpc, subscribe_and_wait

CONFIGURATION_API_VERSION = 1
CONFIGURATION_TOPIC_BASE = f"everest_api/{CONFIGURATION_API_VERSION}/configuration"
ACTIVE_SLOT_TOPIC = f"{CONFIGURATION_TOPIC_BASE}/e2m/active_slot"
CONFIG_UPDATES_TOPIC = f"{CONFIGURATION_TOPIC_BASE}/e2m/config_updates"

# (module_id, parameter_name, implementation_id or None for module-level parameters)
ParameterId = Tuple[str, str, Optional[str]]
# (module_id, parameter_name, implementation_id or None, new value as string)
ParameterUpdate = Tuple[str, str, Optional[str], str]


def configuration_command_topic(command: str) -> str:
    return f"{CONFIGURATION_TOPIC_BASE}/m2e/{command}"


def cfg_param_id(param: ParameterId) -> dict:
    module_id, parameter_name, implementation_id = param
    identifier = {"module_id": module_id, "parameter_name": parameter_name}
    if implementation_id is not None:
        identifier["implementation_id"] = implementation_id
    return identifier


def _parameter_value(value) -> str:
    """Parameter values travel as strings; non-string scalars are sent in their JSON spelling."""
    return value if isinstance(value, str) else json.dumps(value)


def _parameter_values(config_map: Optional[dict]) -> List[dict]:
    return [{"name": name, "value": _parameter_value(value)} for name, value in (config_map or {}).items()]


def _access_flags(access: Optional[dict], names: List[str]) -> dict:
    return {name: bool((access or {}).get(name, False)) for name in names}


def module_definitions_from_config(active_modules: dict) -> List[dict]:
    """Convert the active_modules mapping of an EVerest configuration file into the module
    definitions that load_from_modules takes."""
    definitions = []
    for module_id, module in active_modules.items():
        module = module or {}
        definition = {"module_id": module_id, "module_name": module.get("module")}
        if module.get("standalone"):
            definition["standalone"] = True
        if module.get("connections"):
            definition["connections"] = [
                {"requirement_id": requirement_id,
                 "fulfillments": [{"module_id": target["module_id"],
                                   "implementation_id": target["implementation_id"]} for target in targets]}
                for requirement_id, targets in module["connections"].items()
            ]
        if module.get("config_module"):
            definition["module_parameters"] = _parameter_values(module["config_module"])
        if module.get("config_implementation"):
            definition["implementation_parameters"] = [
                {"implementation_id": implementation_id, "parameters": _parameter_values(config_map)}
                for implementation_id, config_map in module["config_implementation"].items()
            ]
        if module.get("mapping"):
            mapping = module["mapping"]
            definition["mapping"] = {
                "implementations": [
                    {"implementation_id": implementation_id, "mapping": implementation_mapping}
                    for implementation_id, implementation_mapping in (mapping.get("implementations") or {}).items()
                ]
            }
            if mapping.get("module"):
                definition["mapping"]["module"] = mapping["module"]
        config_access = (module.get("access") or {}).get("config")
        if config_access is not None:
            definition["config_access"] = {"config": {
                **_access_flags(config_access, ["allow_global_read", "allow_global_write", "allow_set_read_only"]),
                "module_config_access": [
                    {"module_id": other_module_id,
                     **_access_flags(access, ["allow_read", "allow_write", "allow_set_read_only"])}
                    for other_module_id, access in (config_access.get("modules") or {}).items()
                ],
            }}
        definitions.append(definition)
    return definitions


class ConfigurationApiClient:
    """Drives the configuration API over MQTT and records its notification streams."""

    def __init__(self, mqtt_client: mqtt.Client, listener: Optional[NoticeListener] = None):
        self._client = mqtt_client
        self._listener = listener
        self._lock = threading.Lock()
        self._active_slot_notices: List[dict] = []
        self._config_update_notices: List[dict] = []
        self._decode_errors: List[str] = []

    def subscribe_notices(self) -> None:
        self._client.message_callback_add(ACTIVE_SLOT_TOPIC, self._on_active_slot)
        self._client.message_callback_add(CONFIG_UPDATES_TOPIC, self._on_config_update)
        subscribe_and_wait(self._client, [(ACTIVE_SLOT_TOPIC, 2), (CONFIG_UPDATES_TOPIC, 2)])

    def _decode(self, what: str, msg) -> Optional[dict]:
        # runs on paho's network thread: an uncaught exception here must not propagate
        try:
            return json.loads(msg.payload)
        except (ValueError, TypeError) as exc:
            error = f"failed to decode {what} payload: {exc}; raw={msg.payload!r}"
            logging.error(error)
            with self._lock:
                self._decode_errors.append(error)
            return None

    def _on_active_slot(self, _client, _userdata, msg) -> None:
        notice = self._decode("active_slot", msg)
        if notice is None:
            return
        with self._lock:
            self._active_slot_notices.append(notice)
        if self._listener is not None:
            self._listener(ACTIVE_SLOT_TOPIC, notice)

    def _on_config_update(self, _client, _userdata, msg) -> None:
        notice = self._decode("config_updates", msg)
        if notice is None:
            return
        with self._lock:
            self._config_update_notices.append(notice)
        if self._listener is not None:
            self._listener(CONFIG_UPDATES_TOPIC, notice)

    @property
    def active_slot_notices(self) -> List[dict]:
        with self._lock:
            return list(self._active_slot_notices)

    @property
    def config_update_notices(self) -> List[dict]:
        with self._lock:
            return list(self._config_update_notices)

    @property
    def decode_errors(self) -> List[str]:
        with self._lock:
            return list(self._decode_errors)

    def mark_active_slot_stream(self) -> int:
        """Return the current active_slot notice stream position (see LifecycleApiClient.mark())."""
        return len(self.active_slot_notices)

    def mark_config_update_stream(self) -> int:
        """Return the current config_updates notice stream position (see LifecycleApiClient.mark())."""
        return len(self.config_update_notices)

    def _wait_for(self, notices: Callable[[], List[dict]], predicate: Callable[[dict], bool],
                  timeout_s: float, after_index: int, what: str) -> dict:
        deadline = time.monotonic() + timeout_s
        while time.monotonic() < deadline:
            for notice in notices()[after_index:]:
                if predicate(notice):
                    return notice
            time.sleep(0.05)
        errors = self.decode_errors
        detail = f"; decode errors: {errors}" if errors else ""
        raise TimeoutError(
            f"Timeout waiting for {what} notice; "
            f"received (from index {after_index}): {notices()[after_index:]}{detail}")

    def wait_for_active_slot(self, predicate: Callable[[dict], bool], timeout_s: float = 60.0,
                             after_index: int = 0) -> dict:
        return self._wait_for(lambda: self.active_slot_notices, predicate, timeout_s,
                              after_index, "active_slot")

    def wait_for_active_slot_status(self, status: str, timeout_s: float = 60.0,
                                    after_index: int = 0) -> dict:
        return self.wait_for_active_slot(lambda n: n.get("status") == status, timeout_s, after_index)

    def wait_for_config_update(self, predicate: Callable[[dict], bool], timeout_s: float = 60.0,
                               after_index: int = 0) -> dict:
        return self._wait_for(lambda: self.config_update_notices, predicate, timeout_s,
                              after_index, "config_updates")

    # --- commands ---

    def rpc(self, command: str, payload: dict, timeout_s: float = 10.0) -> dict:
        """Send an arbitrary configuration API command and return the parsed reply."""
        return perform_rpc(self._client, configuration_command_topic(command), payload, timeout_s)

    def list_all_slots(self, timeout_s: float = 10.0) -> dict:
        return self.rpc("list_all_slots", {}, timeout_s)

    def get_active_slot(self, timeout_s: float = 10.0) -> dict:
        return self.rpc("get_active_slot", {}, timeout_s)

    def mark_active_slot(self, slot_id: int, timeout_s: float = 10.0) -> dict:
        return self.rpc("mark_active_slot", {"slot_id": slot_id}, timeout_s)

    def delete_slot(self, slot_id: int, timeout_s: float = 10.0) -> dict:
        return self.rpc("delete_slot", {"slot_id": slot_id}, timeout_s)

    def duplicate_slot(self, slot_id: int, description: Optional[str] = None,
                       timeout_s: float = 10.0) -> dict:
        payload = {"slot_id": slot_id}
        if description is not None:
            payload["new_description"] = description
        return self.rpc("duplicate_slot", payload, timeout_s)

    def load_from_yaml(self, raw_yaml: str, description: Optional[str] = None,
                       slot_id: Optional[int] = None, timeout_s: float = 10.0) -> dict:
        payload = {"raw_yaml": raw_yaml}
        if description is not None:
            payload["description"] = description
        if slot_id is not None:
            payload["slot_id"] = slot_id
        return self.rpc("load_from_yaml", payload, timeout_s)

    def load_from_modules(self, modules: List[dict], description: Optional[str] = None,
                          slot_id: Optional[int] = None, timeout_s: float = 10.0) -> dict:
        """Load module definitions into a slot, see module_definitions_from_config()."""
        payload = {"modules": modules}
        if description is not None:
            payload["description"] = description
        if slot_id is not None:
            payload["slot_id"] = slot_id
        return self.rpc("load_from_modules", payload, timeout_s)

    def get_modules(self, module_names: Optional[List[str]] = None, timeout_s: float = 10.0) -> dict:
        """Manifests of the installed modules; without module_names, of all of them."""
        payload = {"module_names": module_names} if module_names else {}
        return self.rpc("get_modules", payload, timeout_s)

    def get_module_names(self, timeout_s: float = 10.0) -> dict:
        """Names of the installed modules."""
        return self.rpc("get_module_names", {}, timeout_s)

    def set_description(self, slot_id: int, description: str, timeout_s: float = 10.0) -> dict:
        return self.rpc("set_description", {"slot_id": slot_id, "description": description}, timeout_s)

    def get_configuration(self, slot_id: int, force_read_from_db: bool = False,
                          timeout_s: float = 10.0) -> dict:
        return self.rpc("get_configuration",
                        {"slot_id": slot_id, "force_read_from_db": force_read_from_db}, timeout_s)

    def set_config_parameters(self, slot_id: int, updates: List[ParameterUpdate],
                              timeout_s: float = 10.0) -> dict:
        parameter_updates = [
            {"cfg_param_id": cfg_param_id((module_id, parameter_name, implementation_id)), "value": value}
            for module_id, parameter_name, implementation_id, value in updates
        ]
        return self.rpc("set_config_parameters",
                        {"slot_id": slot_id, "parameter_updates": parameter_updates}, timeout_s)

    def get_config_parameters(self, slot_id: int, parameters: List[ParameterId],
                              force_read_from_db: bool = False, timeout_s: float = 10.0) -> dict:
        return self.rpc("get_config_parameters",
                        {"slot_id": slot_id,
                         "parameters": [cfg_param_id(p) for p in parameters],
                         "force_read_from_db": force_read_from_db}, timeout_s)

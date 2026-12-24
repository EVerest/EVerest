# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest

import json
import os
import sys
from pathlib import Path

import yaml
from jsonschema import Draft7Validator


def merge_patch(target, patch):
    if not isinstance(patch, dict):
        return patch
    merged = dict(target) if isinstance(target, dict) else {}
    for key, value in patch.items():
        if value is None:
            merged.pop(key, None)
        else:
            merged[key] = merge_patch(merged.get(key), value)
    return merged


def main():
    specs = Path(__file__).resolve().parents[2] / "docs/source/reference/EVerest_API"
    spec = Path(os.environ.get("EVEREST_API_SPEC_DIR", specs)) / "ev_controller_API.yaml"
    components = yaml.safe_load(spec.read_text())["components"]
    profile = components["schemas"]["CarProfile"]
    patch_schema = components["schemas"]["CarProfilePatch"]
    base = profile["examples"][0]
    validate_patch = Draft7Validator({"components": components, **patch_schema})
    validate_car = Draft7Validator({"components": components, **profile})
    for picker, patch in json.load(sys.stdin):
        for validator, value in ((validate_patch, patch), (validate_car, merge_patch(base, patch))):
            for error in validator.iter_errors(value):
                sys.exit(f"{picker} {list(error.absolute_path)}: {error.message}")


if __name__ == "__main__":
    main()

# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest

from pathlib import Path

from contract import rules, snapshot

REPO_ROOT = Path(__file__).resolve().parents[3]

MANAGER_SOURCE = """
constexpr std::array<std::string_view, 2> EXPERIMENTAL_OPTIONS{
    "into-idle", "lifecycle-api"};

    desc.add_options()("help,h", "produce help message");
    desc.add_options()("config", po::value<std::string>(),
                       "Full path to a config file");
    desc.add_options()("into-idle",
                       "Experimental: boot into Idle");
    desc.add_options()(
        "lifecycle-api", po::value<std::string>()->implicit_value("ro"), "Experimental");
"""

CONFIG_SCHEMA = """
$defs:
  config_map:
    type: object
type: object
properties:
  active_modules:
    patternProperties:
      ^[a-z]+$:
        properties:
          config_module:
            $ref: '#/$defs/config_map'
"""

SHARED_SPEC = """
asyncapi: 3.0.0
info: {version: 1.0.0}
components:
  schemas:
    Token:
      type: object
      properties:
        kind:
          $ref: '#/components/schemas/Kind'
    Kind:
      type: string
      enum: [RFID, PIN]
"""

REFERRING_SPEC = """
asyncapi: 3.0.0
info: {version: 1.0.0}
channels:
  send_token:
    address: m2e/token
    messages:
      send_token:
        payload:
          $ref: 'shared_API.yaml#/components/schemas/Token'
operations:
  send_token:
    action: send
    channel:
      $ref: '#/channels/send_token'
components:
  schemas:
    Kind:
      type: integer
"""


def write_specs(root, **specs):
    directory = root / snapshot.ASYNCAPI_DIR
    directory.mkdir(parents=True)
    for name, text in specs.items():
        (directory / f"{name}.yaml").write_text(text)
    return root


def references(node):
    if isinstance(node, dict):
        if "$ref" in node:
            return [node["$ref"]]
        return [ref for value in node.values() for ref in references(value)]
    if isinstance(node, list):
        return [ref for item in node for ref in references(item)]
    return []


def test_manager_options_are_read_from_the_declarations(tmp_path):
    assert snapshot.collect_manager(tmp_path) is None
    path = tmp_path / snapshot.MANAGER_SOURCE
    path.parent.mkdir(parents=True)
    path.write_text(MANAGER_SOURCE)
    assert snapshot.collect_manager(tmp_path) == {
        "options": {
            "help": {"alias": "h", "takes_value": False},
            "config": {"alias": None, "takes_value": True},
            "into-idle": {"alias": None, "takes_value": False},
            "lifecycle-api": {"alias": None, "takes_value": True},
        },
        "experimental_options": ["into-idle", "lifecycle-api"],
    }


def test_framework_schemas_have_their_references_inlined(tmp_path):
    assert snapshot.collect_framework(tmp_path) == {}
    path = tmp_path / snapshot.FRAMEWORK_SCHEMAS["config"]
    path.parent.mkdir(parents=True)
    path.write_text(CONFIG_SCHEMA)
    config = snapshot.collect_framework(tmp_path)["config"]
    assert "$defs" not in config
    module = config["properties"]["active_modules"]["patternProperties"]["^[a-z]+$"]
    assert module["properties"]["config_module"] == {"type": "object"}


def test_reference_to_another_specification_is_resolved_within_that_specification(tmp_path):
    specs = snapshot.collect_asyncapi(write_specs(tmp_path, shared_API=SHARED_SPEC, referring_API=REFERRING_SPEC))
    payload = specs["referring_API"]["channels"]["send_token"]["messages"]["send_token"]["payload"]
    assert payload == {"type": "object", "properties": {"kind": {"type": "string", "enum": ["RFID", "PIN"]}}}


def test_change_to_a_shared_schema_is_reported_for_the_specification_that_refers_to_it(tmp_path):
    old = snapshot.collect_asyncapi(write_specs(tmp_path / "old", shared_API=SHARED_SPEC, referring_API=REFERRING_SPEC))
    narrowed = SHARED_SPEC.replace("[RFID, PIN]", "[RFID]")
    new = snapshot.collect_asyncapi(write_specs(tmp_path / "new", shared_API=narrowed, referring_API=REFERRING_SPEC))
    findings = rules.diff_asyncapi(old, new)
    assert [(finding.pointer, finding.classification) for finding in findings] == [
        ("asyncapi/referring_API/channels/send_token/messages/send_token/payload/properties/kind/enum", rules.BREAKING)
    ]


def test_recursive_schema_of_another_specification_terminates(tmp_path):
    recursive = SHARED_SPEC.replace("$ref: '#/components/schemas/Kind'", "$ref: '#/components/schemas/Token'")
    specs = snapshot.collect_asyncapi(write_specs(tmp_path, shared_API=recursive, referring_API=REFERRING_SPEC))
    payload = specs["referring_API"]["channels"]["send_token"]["messages"]["send_token"]["payload"]
    assert payload["properties"]["kind"] == {"$ref": "#/components/schemas/Token"}


def test_no_message_of_this_tree_keeps_a_reference_to_another_specification():
    """Such a reference would hide a change to the schema it names."""
    kept = references(snapshot.collect_asyncapi(REPO_ROOT))
    assert [ref for ref in kept if not ref.startswith("#")] == []


def test_every_path_the_snapshot_reads_exists_in_this_tree():
    """A contract file that moves must be followed here, or its part of the contract goes unread."""
    paths = [
        snapshot.ASYNCAPI_DIR, snapshot.MODULES_DIR, snapshot.OCPP_CONFIG_DIR,
        snapshot.RPC_API_TYPES, snapshot.MANAGER_SOURCE, snapshot.PROJECT_FILE, *snapshot.FRAMEWORK_SCHEMAS.values(),
        *snapshot.registry.REGISTRY_FILES.values(),
    ]
    assert [path for path in paths if not (REPO_ROOT / path).exists()] == []


def test_every_part_of_the_contract_is_found_in_this_tree():
    tree = snapshot.snapshot_tree(REPO_ROOT)
    assert tree["asyncapi"] and tree["modules"] and tree["rpc_api"]["types"] and tree["version"]
    assert set(tree["framework"]) == set(snapshot.FRAMEWORK_SCHEMAS)
    assert tree["manager"]["options"] and tree["manager"]["experimental_options"]
    stores = {name.rsplit("/", 1)[0] for name in tree["migrations"]}
    assert stores >= set(snapshot.MIGRATION_FAMILIES.values())


def test_documentation_of_a_config_option_is_not_part_of_the_contract():
    option = {"type": "string", "default": "a", "description": "text", "deprecated": {"deprecated_in": "2026.10.0"}}
    assert snapshot._config_set({"option": option}) == {"option": {"type": "string", "default": "a", "required": False}}

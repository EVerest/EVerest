# EVerest Framework MQTT Topic Structure

This document describes the MQTT topic structure used by the EVerest framework for communication between modules.

## Topic Prefix Structure

The EVerest framework uses a configurable MQTT prefixes for topics. This allows multiple instances of EVerest
to run at the same time using the same broker. The default prefix is `everest`.

## 1. Variables (Vars)

The following structure applies for variable topics:

### Topic Structure

```bash
{everest_prefix}modules/{module_id}/impl/{impl_id}/var/{var_name}
```

### Message Payload Structure

The payload contains the actual variable data in the `data` field.

```json
{
  "data": <variable_value>
}
```

## 2. Commands (Cmds)

The following structure applies for command topics. Modules that provide (implement) the command subscribe to the command topic, while modules that call the command publish to it. Each command call generates a unique UUID as the call ID. The origin field identifies the calling module. Command handlers process the request and publish responses to a separate response topic.

### Topic Structure

```bash
{everest_prefix}modules/{module_id}/impl/{impl_id}/cmd/{cmd_name}
```

### Message Payload Structure

```json
{
  "id": "<unique_call_id>",
  "args": {
    "arg1": "value1",
    "arg2": "value2"
  },
  "origin": "<calling_module_id>"
}
```

## 3. Command Responses

The following structure applies for command response topics. These are used to send back results or errors from command handlers to the calling module. Response topics include the calling module ID for proper routing. The call ID matches the original command request.

### Topic Structure

```bash
{everest_prefix}modules/{module_id}/impl/{impl_id}/cmd/{cmd_name}/response/{calling_module_id}
```

### Message Payload Structure

#### Successful Response

```json
{
  "type": "result",
  "data": {
    "id": "<matching_call_id>",
    "retval": <return_value>,
    "origin": "<responding_module_id>"
  }
}
```

#### Error Response

```json
{
  "type": "result",
  "data": {
    "id": "<matching_call_id>",
    "error": {
      "__everest__error_type": "<error_type>",
      "__everest__error_msg": "<error_message>"
    },
    "origin": "<responding_module_id>"
  }
}
```

### Error Types

Command responses can contain the following error events:

- `MessageParsingError`: JSON parsing error
- `SchemaValidationError`: Schema validation error
- `HandlerException`: Exception in command handler
- `CmdTimeout`: Command execution timeout
- `Shutdown`: System shutdown
- `NotReady`: Module not ready

## 4. Errors

The following structure applies for error topics. Errors are raised by modules and can be subscribed to by other modules. Each error has a unique UUID and includes information about the originating module, implementation, EVSE, and connector if applicable.

### Topic Structure

```bash
{everest_prefix}modules/{module_id}/impl/{impl_id}/error/{error_type}
```

### Message Payload Structure

```json
{
  "type": "<error_namespace>/<error_name>",
  "sub_type": "<error_sub_type>",
  "message": "<error_message>",
  "description": "<error_description>",
  "severity": "<error_severity>",
  "origin": {
    "module_id": "<originating_module>",
    "implementation_id": "<originating_impl>",
    "mapping": {
      "evse": <evse_number>,
      "connector": <connector_number>
    }
  },
  "state": "<error_state>",
  "timestamp": "<iso_timestamp>",
  "uuid": "<unique_error_id>",
  "vendor_id": "<vendor_id>",
  "trigger_value": {
    "text_repr": "<value_as_text>"
  },
  "caused_by": ["<unique_error_id>"]
}
```

`origin.mapping` is only present when the originating module/implementation has a Mapping configured; within
`mapping`, `connector` is itself optional and only present when a connector-level mapping was configured.
`trigger_value` is only present when the raising module named the value that caused the error; `text_repr` is that
value as text, as the raising module would print it (e.g. `"85.3 degC"`). The payload published when an error is
cleared is the full error object, `trigger_value` included; it holds the value the module passed when clearing the
error, or the last one the error had.
`caused_by` is only present when the raising module named the errors this error is a consequence of; it lists their
`uuid`s.

An error is published on its topic when it is raised, when it is cleared, with a `state` other than `Active`, and
when it is updated while active. An update carries the `uuid` of the active error, `state` `Active` and the updated
`message`, `description`, `vendor_id`, `trigger_value` and `caused_by`. All three are published with the `msg_type`
`ErrorStateUpdate`; a subscriber tells them apart by the `state` of the error and by whether an error with that
`uuid` is already active.

## 5. Configuration

The following structure applies for configuration messages. Modules publish requests to a shared request topic.
The manager handles them and routes responses back to the requesting module's private response topic.

### Topic Structure

```bash
# Request (published by module, subscribed by manager)
{everest_prefix}config/request

# Response (published by manager, subscribed by requesting module)
{everest_prefix}modules/{module_id}/response

# Runtime set: manager forwards SetRequest to target module
{everest_prefix}modules/{module_id}/config/set_request

# Runtime set: target module replies to manager
{everest_prefix}modules/{module_id}/config/set_response

# Change notification: manager informs a module about an accepted change
{everest_prefix}modules/{module_id}/config/updates
```

### Message Payload Structure

All configuration messages use `ConfigurationRequest` / `ConfigurationResponse` as the `msg_type`. The `data`
field holds the request or response object.

Every request carries an `id`, a UUID, and its response repeats it, error responses included. This holds for the
requests of a module on `config/request` and for the set requests the manager forwards to a module. The requester
delivers a response to the pending request with the same `id` and drops a response whose `id` matches no pending
request, such as a late response to a request that timed out. A request without `id` is not answered.

The retained topics a module reads at startup (interfaces, types, settings, schemas, manifests, module names) are
not responses to a request. Their messages are delivered by topic alone, whatever their `data` contains.

#### Get Own Module Configuration

Used during module startup to retrieve the module's own configuration.

```json
{
  "msg_type": "ConfigurationRequest",
  "data": {
    "type": "Get",
    "origin": "<module_id>",
    "request": { "type": "Module" },
    "id": "<request_id>"
  }
}
```

#### Get All Accessible Module Configurations

Retrieves configurations of all modules the requesting module has read access to.

```json
{
  "msg_type": "ConfigurationRequest",
  "data": {
    "type": "Get",
    "origin": "<module_id>",
    "request": { "type": "All" },
    "id": "<request_id>"
  }
}
```

#### Get a Specific Configuration Value

Retrieves a single parameter identified by module, parameter name, and optional implementation ID.

```json
{
  "msg_type": "ConfigurationRequest",
  "data": {
    "type": "Get",
    "origin": "<module_id>",
    "request": {
      "type": "Value",
      "identifier": {
        "module_id": "<target_module_id>",
        "configuration_parameter_name": "<param_name>",
        "module_implementation_id": "<impl_id>"
      }
    },
    "id": "<request_id>"
  }
}
```

`module_implementation_id` is optional and defaults to the module-level scope (`"!module"`) when omitted.

#### Get All Accessible Module Mappings

Retrieves requirement mappings of all modules the requesting module has read access to.

```json
{
  "msg_type": "ConfigurationRequest",
  "data": {
    "type": "Get",
    "origin": "<module_id>",
    "request": { "type": "AllMappings" },
    "id": "<request_id>"
  }
}
```

#### Set a Configuration Value

Updates a configuration parameter at runtime. `value` is always the string representation of the new value,
independent of the underlying data type. The manager persists the change first; for ReadWrite parameters it
additionally forwards the request to the target module afterwards so the module can apply it at runtime; see below.

```json
{
  "msg_type": "ConfigurationRequest",
  "data": {
    "type": "Set",
    "origin": "<module_id>",
    "request": {
      "identifier": {
        "module_id": "<target_module_id>",
        "configuration_parameter_name": "<param_name>",
        "module_implementation_id": "<impl_id>"
      },
      "value": "<string_value>"
    },
    "id": "<request_id>"
  }
}
```

#### Forwarded Set Request (Manager → Target Module)

For ReadWrite parameters the manager forwards the validated SetRequest to the target module on a dedicated topic,
in the same wrapper as the module-to-manager request. `origin` is empty and `id` identifies the forwarded request,
not the request of the module that asked for the change.

Topic: `{everest_prefix}modules/{target_module_id}/config/set_request`

```json
{
  "msg_type": "ConfigurationRequest",
  "data": {
    "type": "Set",
    "origin": "",
    "request": {
      "identifier": {
        "module_id": "<target_module_id>",
        "configuration_parameter_name": "<param_name>",
        "module_implementation_id": "<impl_id>"
      },
      "value": "<string_value>"
    },
    "id": "<request_id>"
  }
}
```

#### Module Set Response (Target Module → Manager)

The target module replies with a standard set response that repeats the `id` of the forwarded request.

Topic: `{everest_prefix}modules/{target_module_id}/config/set_response`

```json
{
  "msg_type": "ConfigurationResponse",
  "data": {
    "status": "Ok",
    "status_info": "",
    "type": "Set",
    "response": { "status": "Accepted", "status_info": "" },
    "id": "<request_id>"
  }
}
```

#### Change Notification (Manager → Module)

For every parameter change of the active slot that the manager accepted, it publishes a notification to each
module that may read the changed module's configuration, the changed module included. The module that requested
the change is not notified; it receives the result as its response. `status` is `Accepted` if the target module
applied the value at runtime and `RebootRequired` if it applies on the next start. `origin` is the requesting
module and is omitted for changes from outside EVerest. Notifications are not retained.

Topic: `{everest_prefix}modules/{module_id}/config/updates`

```json
{
  "msg_type": "ConfigurationRequest",
  "data": {
    "identifier": {
      "module_id": "<changed_module_id>",
      "configuration_parameter_name": "<param_name>",
      "module_implementation_id": "<impl_id>"
    },
    "value": "<string_value>",
    "status": "Accepted",
    "origin": "<requesting_module_id>"
  }
}
```

#### Response (Manager → Requesting Module)

The manager always responds on `{everest_prefix}modules/{origin}/response`. The `type` and `response` fields
mirror the request type. `type` is omitted when `status` is not `Ok`. `id` is the `id` of the request.

```json
{
  "msg_type": "ConfigurationResponse",
  "data": {
    "status": "Ok",
    "status_info": "",
    "type": "Get",
    "response": {
      "type": "Module",
      "data": { }
    },
    "id": "<request_id>"
  }
}
```

For set responses the inner `response` object contains a `status` field instead of `data`:

```json
{
  "msg_type": "ConfigurationResponse",
  "data": {
    "status": "Ok",
    "status_info": "",
    "type": "Set",
    "response": { "status": "Accepted", "status_info": "" },
    "id": "<request_id>"
  }
}
```

### Response Status Values

Top-level `status` values:

- `Ok`: Request handled successfully
- `Error`: An error occurred; details in `status_info`. Error responses carry no `type` field, and
  their `response` field is `null`. This includes requests from an unknown origin module and
  unexpected errors during request handling — the manager always replies once a request could be
  parsed.
- `AccessDenied`: The requesting module lacks permission to access the target configuration

Set-specific `response.status` values:

- `Accepted`: Value was persisted and the running target module applied it at runtime immediately
- `Rejected`: Value was NOT persisted (e.g. it failed datatype validation or writing to storage failed);
  details in `status_info`
- `RebootRequired`: Value was persisted and takes effect after the next restart. Returned whenever the
  change could not be applied at runtime: the parameter is not runtime-changeable (e.g. ReadOnly), the
  modules are not running, no runtime forwarding to the target module is available, or the running
  module did not apply the change at runtime (it requires a restart, or it rejected the runtime change —
  the persisted value still applies on the next boot)

# SPDX-FileCopyrightText: 2026 Kenta IDA <fuga@fugafuga.org>
# SPDX-License-Identifier: BSL-1.0
"""A minimal, hand-rolled JSON Schema (Draft 2020-12 subset) checker.

This environment has no `jsonschema` package installed and this repository
does not add a new pinned dependency file for a host-only test spike (see
the task boundaries), so this module implements just enough of Draft
2020-12 to structurally validate instances against the D2B oracle's own
`schemas/*.schema.json` files -- `$ref` (local only), `oneOf`, `type`,
`const`, `enum`, `required`, `properties`/`additionalProperties`,
`propertyNames`, `maxProperties`, `pattern`, `minLength`/`maxLength`,
`minItems`/`maxItems`/`uniqueItems`/`items`, `minimum`/`maximum`.

This is intentionally *not* a general-purpose JSON Schema implementation --
only the keywords actually used by the four D2B schema files are
supported. Schema files are always loaded from `$D2B_ORACLE` at test time;
nothing here embeds or copies any schema content.
"""

from __future__ import annotations

import re
from typing import Any


class SchemaValidationError(Exception):
    def __init__(self, path: str, message: str) -> None:
        super().__init__(f"{path}: {message}")
        self.path = path
        self.message = message


def _resolve_ref(root: dict, ref: str) -> dict:
    if not ref.startswith("#/"):
        raise SchemaValidationError("$ref", f"only local refs are supported, got {ref!r}")
    node: Any = root
    for token in ref[2:].split("/"):
        token = token.replace("~1", "/").replace("~0", "~")
        if isinstance(node, dict) and token in node:
            node = node[token]
        elif isinstance(node, list) and token.isdigit():
            node = node[int(token)]
        else:
            raise SchemaValidationError("$ref", f"unresolved ref {ref!r}")
    return node


def _is_int(value: Any) -> bool:
    return isinstance(value, int) and not isinstance(value, bool)


def _check(root: dict, schema: dict, instance: Any, path: str) -> None:
    if "$ref" in schema:
        _check(root, _resolve_ref(root, schema["$ref"]), instance, path)
        return

    if "oneOf" in schema:
        matched = 0
        errors = []
        for index, alt in enumerate(schema["oneOf"]):
            try:
                _check(root, alt, instance, f"{path}(oneOf[{index}])")
            except SchemaValidationError as exc:
                errors.append(str(exc))
            else:
                matched += 1
        if matched != 1:
            raise SchemaValidationError(
                path, f"oneOf matched {matched} alternatives (want exactly 1): {errors}"
            )
        return

    schema_type = schema.get("type")
    if schema_type == "object" and not isinstance(instance, dict):
        raise SchemaValidationError(path, "expected object")
    if schema_type == "array" and not isinstance(instance, list):
        raise SchemaValidationError(path, "expected array")
    if schema_type == "string" and not isinstance(instance, str):
        raise SchemaValidationError(path, "expected string")
    if schema_type == "integer" and not _is_int(instance):
        raise SchemaValidationError(path, "expected integer")
    if schema_type == "boolean" and not isinstance(instance, bool):
        raise SchemaValidationError(path, "expected boolean")

    if "const" in schema and instance != schema["const"]:
        raise SchemaValidationError(path, f"expected const {schema['const']!r}, got {instance!r}")
    if "enum" in schema and instance not in schema["enum"]:
        raise SchemaValidationError(path, f"{instance!r} not in enum {schema['enum']!r}")

    if isinstance(instance, str):
        if "pattern" in schema and not re.fullmatch(schema["pattern"], instance):
            raise SchemaValidationError(path, f"{instance!r} does not match {schema['pattern']!r}")
        if "minLength" in schema and len(instance) < schema["minLength"]:
            raise SchemaValidationError(path, "shorter than minLength")
        if "maxLength" in schema and len(instance) > schema["maxLength"]:
            raise SchemaValidationError(path, "longer than maxLength")

    if _is_int(instance):
        if "minimum" in schema and instance < schema["minimum"]:
            raise SchemaValidationError(path, "below minimum")
        if "maximum" in schema and instance > schema["maximum"]:
            raise SchemaValidationError(path, "above maximum")

    if isinstance(instance, list):
        if "minItems" in schema and len(instance) < schema["minItems"]:
            raise SchemaValidationError(path, "fewer than minItems")
        if "maxItems" in schema and len(instance) > schema["maxItems"]:
            raise SchemaValidationError(path, "more than maxItems")
        if schema.get("uniqueItems") and len(instance) != len(
            {repr(item) for item in instance}
        ):
            raise SchemaValidationError(path, "items are not unique")
        if "items" in schema:
            for index, item in enumerate(instance):
                _check(root, schema["items"], item, f"{path}[{index}]")

    if isinstance(instance, dict):
        required = schema.get("required", [])
        missing = [key for key in required if key not in instance]
        if missing:
            raise SchemaValidationError(path, f"missing required fields {missing}")
        if "maxProperties" in schema and len(instance) > schema["maxProperties"]:
            raise SchemaValidationError(path, "more than maxProperties")
        properties = schema.get("properties", {})
        for key, value in instance.items():
            if key in properties:
                _check(root, properties[key], value, f"{path}.{key}")
        if schema.get("additionalProperties") is False:
            unknown = [key for key in instance if key not in properties]
            if unknown:
                raise SchemaValidationError(path, f"unexpected fields {unknown}")
        if "propertyNames" in schema:
            for key in instance:
                _check(root, schema["propertyNames"], key, f"{path}.<key {key!r}>")


def validate(schema_document: dict, instance: Any) -> None:
    """Validate `instance` against a full JSON Schema *document* (has `$id`).

    Raises `SchemaValidationError` on the first violation found.
    """

    _check(schema_document, schema_document, instance, "$")

"""Write one status record of the SolStation Android app to DynamoDB.

API Gateway examines the write API key before it calls this function. The function
accepts a flat JSON object, adds the server time `ts` and a TTL of 48 hours,
and writes one item.
"""
import base64
import json
import os
import re
import time
from decimal import Decimal

TTL_SECONDS = 48 * 3600
MAX_BODY_BYTES = 4096
MAX_FIELDS = 40
MAX_STRING_LEN = 64
MAX_ABS_NUMBER = 10**12
# Use fullmatch with these patterns. With match, "$" also accepts a final "\n".
FIELD_RE = re.compile(r"[a-z][a-z0-9_]{0,39}")
DEVICE_ID_RE = re.compile(r"[A-Za-z0-9_.-]{1,64}")
# The function sets these attributes. A request cannot set them.
RESERVED_FIELDS = {"ts", "ttl"}

_table = None


def _get_table():
    global _table
    if _table is None:
        import boto3  # The Lambda runtime has boto3. The unit tests do not need it.

        _table = boto3.resource("dynamodb").Table(os.environ["TABLE_NAME"])
    return _table


def _reject_constant(name):
    raise ValueError(f"unsupported number {name}")


def _clean_value(key, value):
    if isinstance(value, bool):
        return value
    if isinstance(value, (int, Decimal)):
        if abs(value) >= MAX_ABS_NUMBER:
            raise ValueError(f"number out of range: {key}")
        # DynamoDB rejects numbers with too many digits or a very small exponent.
        return round(value, 6) if isinstance(value, Decimal) else value
    if isinstance(value, str) and len(value) <= MAX_STRING_LEN:
        return value
    raise ValueError(f"unsupported value: {key}")


def parse_item(body, now):
    """Return the DynamoDB item for a request body. Raise ValueError if the body is not correct."""
    if not body:
        raise ValueError("empty body")
    if len(body.encode("utf-8")) > MAX_BODY_BYTES:
        raise ValueError("body too large")
    data = json.loads(body, parse_float=Decimal, parse_constant=_reject_constant)
    if not isinstance(data, dict):
        raise ValueError("body must be a JSON object")
    if len(data) > MAX_FIELDS:
        raise ValueError("too many fields")
    device_id = data.get("device_id")
    if not isinstance(device_id, str) or not DEVICE_ID_RE.fullmatch(device_id):
        raise ValueError("device_id missing or not correct")

    item = {}
    for key, value in data.items():
        if key in RESERVED_FIELDS or not FIELD_RE.fullmatch(key):
            raise ValueError(f"field not allowed: {key[:40]}")
        item[key] = _clean_value(key, value)
    item["ts"] = now
    item["ttl"] = now + TTL_SECONDS
    return item


def _response(status, body):
    return {
        "statusCode": status,
        "headers": {"Content-Type": "application/json"},
        "body": json.dumps(body),
    }


def handler(event, context):
    now = int(time.time())
    try:
        body = event.get("body")
        if body and event.get("isBase64Encoded"):
            body = base64.b64decode(body).decode("utf-8")
        item = parse_item(body, now)
    except ValueError as e:
        # JSONDecodeError, UnicodeDecodeError and binascii.Error are subclasses of ValueError.
        return _response(400, {"error": str(e)})
    _get_table().put_item(Item=item)
    return _response(200, {"ok": True, "ts": now})

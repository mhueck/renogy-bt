"""Return the most recent status record of one device from DynamoDB.

API Gateway examines the read API key before it calls this function. The
function reads one item, and gives the age of the record in `age_s`.
"""
import json
import os
import re
import time
from decimal import Decimal

DEFAULT_DEVICE_ID = "van"
# Use fullmatch with this pattern. With match, "$" also accepts a final "\n".
DEVICE_ID_RE = re.compile(r"[A-Za-z0-9_.-]{1,64}")

_table = None


def _get_table():
    global _table
    if _table is None:
        import boto3  # The Lambda runtime has boto3. The unit tests do not need it.

        _table = boto3.resource("dynamodb").Table(os.environ["TABLE_NAME"])
    return _table


def _json_number(value):
    if isinstance(value, Decimal):
        return int(value) if value == value.to_integral_value() else float(value)
    raise TypeError(f"cannot serialize {type(value).__name__}")


def latest_item(table, device_id, now):
    """Return the most recent item of `device_id`, or None if there is no item that is not expired."""
    resp = table.query(
        KeyConditionExpression="device_id = :d",
        ExpressionAttributeValues={":d": device_id},
        ScanIndexForward=False,
        Limit=1,
    )
    items = resp.get("Items") or []
    if not items:
        return None
    item = dict(items[0])
    # DynamoDB deletes an expired item some time after its TTL. Thus the function ignores it here.
    ttl = item.pop("ttl", None)
    if ttl is not None and ttl <= now:
        return None
    item["age_s"] = max(0, now - int(item["ts"]))
    return item


def _response(status, body):
    return {
        "statusCode": status,
        "headers": {"Content-Type": "application/json", "Cache-Control": "no-store"},
        "body": json.dumps(body, default=_json_number),
    }


def handler(event, context):
    params = event.get("queryStringParameters") or {}
    device_id = params.get("device_id") or DEFAULT_DEVICE_ID
    if not DEVICE_ID_RE.fullmatch(device_id):
        return _response(400, {"error": "device_id not correct"})
    item = latest_item(_get_table(), device_id, int(time.time()))
    if item is None:
        return _response(404, {"error": "no data in the last 48 h"})
    return _response(200, item)

#!/usr/bin/env python3
"""Tests for the read Lambda. No AWS access: a fake table gives the items.

    python3 cloud/tests/test_read.py
"""
import json
import os
import sys
import time
import unittest
from decimal import Decimal

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "src"))

import read  # noqa: E402


class FakeTable:
    """Keeps items sorted by `ts`, and does a query like DynamoDB with `ScanIndexForward=False`."""

    def __init__(self, items):
        self.items = items
        self.queries = []

    def query(self, **kwargs):
        self.queries.append(kwargs)
        device_id = kwargs["ExpressionAttributeValues"][":d"]
        rows = sorted((i for i in self.items if i["device_id"] == device_id), key=lambda i: i["ts"])
        if not kwargs.get("ScanIndexForward", True):
            rows.reverse()
        return {"Items": rows[: kwargs.get("Limit", len(rows))]}


def item(device_id, ts, **fields):
    return {"device_id": device_id, "ts": Decimal(ts), "ttl": Decimal(ts + 48 * 3600), **fields}


def call(params=None):
    resp = read.handler({"queryStringParameters": params}, None)
    return resp["statusCode"], json.loads(resp["body"])


class HandlerTest(unittest.TestCase):
    def setUp(self):
        self.now = int(time.time())
        self.table = FakeTable([
            item("van", self.now - 600, bat_pct=Decimal("80.1")),
            item("van", self.now - 30, bat_pct=Decimal("79.5"), bat_age_s=Decimal(12), gps_live=Decimal(1)),
            item("other", self.now - 5, bat_pct=Decimal("10")),
        ])
        read._table = self.table

    def test_returns_most_recent_item_of_default_device(self):
        status, body = call()
        self.assertEqual(status, 200)
        self.assertEqual(body["device_id"], "van")
        self.assertEqual(body["bat_pct"], 79.5)
        self.assertIsInstance(body["bat_age_s"], int)
        self.assertEqual(body["gps_live"], 1)
        self.assertNotIn("ttl", body)
        self.assertLessEqual(abs(body["age_s"] - 30), 2)
        q = self.table.queries[0]
        self.assertEqual((q["ScanIndexForward"], q["Limit"]), (False, 1))

    def test_selects_device_by_query_parameter(self):
        status, body = call({"device_id": "other"})
        self.assertEqual((status, body["bat_pct"]), (200, 10))

    def test_unknown_device_gives_404(self):
        self.assertEqual(call({"device_id": "nobody"})[0], 404)

    def test_expired_item_gives_404(self):
        self.table.items = [item("van", self.now - 49 * 3600, bat_pct=Decimal(5))]
        self.assertEqual(call()[0], 404)

    def test_incorrect_device_id_gives_400(self):
        for device_id in ["van/x", "a" * 65, "van x", "van\n"]:
            with self.subTest(device_id=device_id):
                self.assertEqual(call({"device_id": device_id})[0], 400)
        self.assertEqual(self.table.queries, [])

    def test_no_store_header(self):
        resp = read.handler({"queryStringParameters": None}, None)
        self.assertEqual(resp["headers"]["Cache-Control"], "no-store")


if __name__ == "__main__":
    unittest.main()

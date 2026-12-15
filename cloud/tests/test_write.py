#!/usr/bin/env python3
"""Tests for the write Lambda. No AWS access: a fake table records the items.

    python3 cloud/tests/test_write.py
"""
import json
import os
import sys
import unittest
from decimal import Decimal

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "src"))

import write as app  # noqa: E402


class FakeTable:
    def __init__(self):
        self.items = []

    def put_item(self, Item):
        self.items.append(Item)


def call(body, base64_encoded=False):
    return app.handler({"body": body, "isBase64Encoded": base64_encoded}, None)


class HandlerTest(unittest.TestCase):
    def setUp(self):
        self.table = FakeTable()
        app._table = self.table

    def test_writes_item_with_ts_and_48h_ttl(self):
        body = json.dumps({"device_id": "van", "bat_pct": 87.5, "bat_age_s": 30, "lat": 47.12346})
        resp = call(body)
        self.assertEqual(resp["statusCode"], 200)
        item = self.table.items[0]
        self.assertEqual(item["device_id"], "van")
        self.assertEqual(item["bat_pct"], Decimal("87.5"))
        self.assertEqual(item["bat_age_s"], 30)
        self.assertEqual(item["lat"], Decimal("47.12346"))
        self.assertEqual(item["ttl"] - item["ts"], 48 * 3600)

    def test_reads_base64_body(self):
        import base64

        body = base64.b64encode(b'{"device_id": "van", "bat_pct": 50}').decode()
        self.assertEqual(call(body, base64_encoded=True)["statusCode"], 200)

    def test_rounds_decimals_to_6_places(self):
        call(json.dumps({"device_id": "van", "x": 1e-200}))
        self.assertEqual(self.table.items[0]["x"], Decimal("0"))

    def test_rejects_incorrect_bodies(self):
        bad = [
            None,
            "",
            "not json",
            "[1, 2]",
            json.dumps({"bat_pct": 50}),
            json.dumps({"device_id": "van/../x"}),
            json.dumps({"device_id": "van\n"}),
            json.dumps({"device_id": "van", "ts\n": 1}),
            json.dumps({"device_id": "van", "bat_v\n": 1}),
            json.dumps({"device_id": "van", "ttl": 1}),
            json.dumps({"device_id": "van", "ts": 1}),
            json.dumps({"device_id": "van", "Bad-Key": 1}),
            json.dumps({"device_id": "van", "nested": {"a": 1}}),
            json.dumps({"device_id": "van", "s": "x" * 65}),
            json.dumps({"device_id": "van", "big": 10**13}),
            '{"device_id": "van", "x": NaN}',
            json.dumps({"device_id": "van", **{f"f{i}": i for i in range(40)}}),
            json.dumps({"device_id": "van", "pad": "x" * 60, "p": ["x" * 100] * 50}),
        ]
        for body in bad:
            with self.subTest(body=(body or "")[:60]):
                self.assertEqual(call(body)["statusCode"], 400)
        self.assertEqual(self.table.items, [])


if __name__ == "__main__":
    unittest.main()

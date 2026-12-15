# SolStation Cloud Telemetry

The Android app sends a small status record every 5 minutes (one retry each minute after an error) as an HTTPS `POST` with an `x-api-key` header. API Gateway checks the key, a Python Lambda adds the server time and a 48 h TTL, and writes one DynamoDB item. A second API with its own key returns the most recent record.

```
SolStation app ──POST + write key──▶ Write API ──▶ Lambda write.py (dynamodb:PutItem only) ──▶ DynamoDB
any client     ──GET  + read key ──▶ Read API  ──▶ Lambda read.py  (dynamodb:Query only)   ◀──  (TTL 48 h)
```

The write and read APIs are separate REST APIs, each with its own usage plan and key, so the write key cannot read and the read key cannot write (a usage-plan key can call every method of the stages in its plan, so one API with two keys would not separate them).

Both keys are throttled to **~5 requests/minute**: the token bucket holds 1 token and refills 1 token every 12 s (`RateLimit: 0.0833`, `BurstLimit: 1`), plus a quota of 2000 requests/day. A request that arrives earlier gets `429 Too Many Requests`. API Gateway applies throttles on a best-effort basis, so treat them as targets, not hard ceilings. The app needs at most 1 request/minute (retry interval), so the limit does not affect it; a throttled push is retried after 1 minute.

## Record fields

| Field | Unit | Source |
|---|---|---|
| `device_id` | – | Settings → Cloud Push → Device ID (DynamoDB partition key) |
| `ts` | epoch s | Set by the Lambda (server time, sort key) |
| `ttl` | epoch s | Set by the Lambda: `ts` + 48 h |
| `bat_pct` | % | Battery remaining capacity |
| `bat_v` | V | Battery voltage |
| `bat_w` | W | Battery power at the last read (negative = discharging) |
| `bat_w_avg_1h` | W | Mean battery power over the last hour (negative = net draw). Omitted until 5 min of data exist |
| `bat_temp` | °C | Battery (BMS) temperature |
| `pv_w` / `alt_w` | W | Solar and alternator charge power |
| `fridge_temp_0` / `fridge_temp_1` | °C | Fridge compartment temperatures |
| `lat` / `lon` | ° | Last known good GPS position (also when the beacon is off) |
| `gps_live` | 0/1 | 1 = position is from a live GPS fix (< 60 s old), 0 = last known position |
| `bat_age_s`, `chg_age_s`, `fridge_age_s` | s | Age of the last successful read of each device |

A value that is unknown (device disabled or never read) is omitted. Check the `*_age_s` fields to detect stale data. The read API removes `ttl` and adds `age_s` (seconds since the Lambda received the record).

## Deploy

Needs the [AWS SAM CLI](https://docs.aws.amazon.com/serverless-application-model/latest/developerguide/install-sam-cli.html) and AWS credentials for your account.

```bash
cd cloud
sam deploy --guided            # first time: stack name e.g. solstation-telemetry, pick a region
# later updates: sam deploy
```

Read the outputs, then get the two key values:

```bash
aws cloudformation describe-stacks --stack-name solstation-telemetry --query 'Stacks[0].Outputs'
aws apigateway get-api-key --include-value --api-key <WriteApiKeyId> --query value --output text
aws apigateway get-api-key --include-value --api-key <ReadApiKeyId> --query value --output text
```

In the app: **Settings → Cloud Push**, enable it, enter `WriteEndpointUrl` and the write key, then **Save Settings & Apply**. The **Cloud Push** card on the Dashboard shows the count of sent records and the last error.

Smoke test. Wait 12 s between two requests with the same key, or you get `429`:

```bash
# Write: expect {"ok": true, ...}
curl -s -X POST "$WRITE_URL" -H "x-api-key: $WRITE_KEY" -H 'Content-Type: application/json' -d '{"device_id":"test","bat_pct":50}'
# Read: expect the record above with "age_s"
curl -s "$READ_URL?device_id=test" -H "x-api-key: $READ_KEY"
# Denials: expect 403 for all three (no key, write key on read API, read key on write API)
curl -s -o /dev/null -w '%{http_code}\n' "$READ_URL"
curl -s -o /dev/null -w '%{http_code}\n' "$READ_URL" -H "x-api-key: $WRITE_KEY"
curl -s -o /dev/null -w '%{http_code}\n' -X POST "$WRITE_URL" -H "x-api-key: $READ_KEY" -d '{"device_id":"test"}'
```

## Read the most recent record

```bash
curl -s "$READ_URL" -H "x-api-key: $READ_KEY"          # device_id defaults to "van"
curl -s "$READ_URL?device_id=van" -H "x-api-key: $READ_KEY"
```

Responses: `200` with the record as JSON, `404` if the device has no record in the last 48 h, `400` for a malformed `device_id`, `403` for a missing or wrong key, `429` if throttled. Responses carry `Cache-Control: no-store`.

For a history (all records of the last hour), query DynamoDB directly with your AWS credentials:

```bash
aws dynamodb query --table-name <TableName> \
  --key-condition-expression 'device_id = :d AND ts > :t' \
  --expression-attribute-values "{\":d\":{\"S\":\"van\"},\":t\":{\"N\":\"$(( $(date +%s) - 3600 ))\"}}"
```

DynamoDB deletes expired items within a few days after `ttl`, not at the exact time. For a strict 48 h window, add a filter. `ttl` is a DynamoDB reserved word, so use a placeholder: `--filter-expression '#t > :n' --expression-attribute-names '{"#t":"ttl"}'` and add `":n":{"N":"<now>"}` to the values.

## Security notes

- Each API key is the only credential for its API. Anyone with the write key can **write** records (not read them); anyone with the read key can read the **most recent** record of a device, including its GPS position. Each key is limited to ~5 requests/minute and 2000 requests/day. If a key leaks, create a new key in that usage plan and delete the old one.
- The app refuses to send the key over plain `http://` and does not follow redirects, so the key is only sent to the configured host.
- The Lambda accepts only a flat JSON object (max. 4 KB, 40 fields, lower-case field names, numbers < 10¹², strings ≤ 64 characters) and cannot overwrite `ts` or `ttl`.

## Tests

```bash
python3 cloud/tests/test_write.py
python3 cloud/tests/test_read.py
```

"""Publish a dataset snapshot and verify deterministic, point-in-time replay."""
import hashlib
import json
import os
import uuid
from datetime import datetime, timezone

import boto3
from botocore.config import Config

def timestamp(value):
    dt = datetime.fromisoformat(value)
    if dt.tzinfo is None:
        raise ValueError("timezone required")
    return dt.astimezone(timezone.utc)

def sha(data):
    return hashlib.sha256(data).hexdigest()

def publish(client, bucket, key, payload, codec="rs42"):
    result = client.put_object(Bucket=bucket, Key=key, Body=payload,
                               Metadata={"titan-codec":codec})
    return {"bucket":bucket, "key":key, "version":result["VersionId"], "sha256":sha(payload)}

def verified(client, ref):
    result = client.get_object(Bucket=ref["bucket"], Key=ref["key"], VersionId=ref["version"])
    data = result["Body"].read()
    if result["VersionId"] != ref["version"] or sha(data) != ref["sha256"]:
        raise ValueError("snapshot integrity failure")
    return data

def replay(client, snapshot, as_of):
    cutoff = timestamp(as_of)
    rows = []
    for ref in json.loads(verified(client, snapshot))["files"]:
        for row in json.loads(verified(client, ref)):
            event = timestamp(row["event"])
            available = timestamp(row["available"])
            if available < event:
                raise ValueError("availability precedes event")
            if available <= cutoff:
                rows.append((event, row["sequence"], row))
    rows.sort(key=lambda item:item[:2])
    if len({item[:2] for item in rows}) != len(rows):
        raise ValueError("ambiguous event order")
    return [item[2] for item in rows]

def main():
    client = boto3.client("s3", region_name="us-east-1",
        endpoint_url=os.getenv("TITAN_URL","http://127.0.0.1:9000"),
        aws_access_key_id=os.environ["ACCESS_KEY"], aws_secret_access_key=os.environ["SECRET_KEY"],
        config=Config(signature_version="s3v4", s3={"addressing_style":"path","payload_signing_enabled":True}))
    prefix = uuid.uuid4().hex
    key = prefix+"/quotes.json"
    # Integer ticks avoid binary floating-point ambiguity. The late report is older
    # in exchange time but cannot be observed at the first decision boundary.
    rows = [
        dict(sequence=2, event="2026-01-05T09:30:01Z", available="2026-01-05T09:30:02Z", price_ticks=10001),
        dict(sequence=1, event="2026-01-05T09:30:00Z", available="2026-01-05T09:30:05Z", price_ticks=9998),
    ]
    data = publish(client, "research", key, json.dumps(rows).encode())
    snapshot = publish(client, "research", prefix+"/snapshot.json",
                       json.dumps({"files":[data]},sort_keys=True).encode(), "replica")
    publish(client, "research", key, b"[]")
    early = replay(client, snapshot, "2026-01-05T09:30:03Z")
    later = replay(client, snapshot, "2026-01-05T09:30:06Z")
    assert early == [rows[0]] and later == rows[::-1]
    print(json.dumps(snapshot, indent=2))
    print("PASS version pinning, SHA-256, late arrivals and stable replay order")

if __name__ == "__main__":
    main()

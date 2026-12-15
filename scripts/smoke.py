"""Exercise an already running Compose or port-forwarded endpoint."""
import os
import time
import urllib.request
import uuid
import boto3
from botocore.config import Config

url=os.getenv("TITAN_URL","http://127.0.0.1:"+os.getenv("TITAN_PORT","9000"))
for _ in range(90):
    try:
        with urllib.request.urlopen(url+"/metrics",timeout=3) as resp:
            if b"titan_live_disks 7" in resp.read():
                urllib.request.urlopen(url+"/readyz",timeout=5).close()
                break
    except OSError: pass
    time.sleep(1)
else: raise SystemExit("cluster failed readiness")
s=boto3.client("s3",endpoint_url=url,region_name="us-east-1",
    aws_access_key_id=os.environ["ACCESS_KEY"],aws_secret_access_key=os.environ["SECRET_KEY"],
    config=Config(signature_version="s3v4",s3={"addressing_style":"path","payload_signing_enabled":True}))
obj=dict(Bucket="smoke",Key=uuid.uuid4().hex)
for codec in ["replica","rs42"]:
    data=os.urandom(8193)
    v=s.put_object(**obj,Body=data,Metadata={"titan-codec":codec})["VersionId"]
    assert s.head_object(**obj)["ContentLength"]==len(data)
    assert s.get_object(**obj,Range="bytes=7-15")["Body"].read()==data[7:16]
    s.delete_object(**obj)
    assert s.get_object(**obj,VersionId=v)["Body"].read()==data
    print(codec,"PASS",v)

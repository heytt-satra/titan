import hashlib, time, urllib.request, urllib.error
import boto3
from concurrent.futures import ThreadPoolExecutor
from botocore.auth import S3SigV4Auth
from botocore.awsrequest import AWSRequest
from botocore.credentials import Credentials
from botocore.config import Config
from botocore.exceptions import ClientError
from cluster import Cluster, addr, BASE, until, run

url = "http://"+addr(10)
def http(path):
    return urllib.request.urlopen(url+path,timeout=4).read()

def client(c):
    return boto3.client("s3",endpoint_url=url,region_name="us-east-1",
        aws_access_key_id=c.env["ACCESS_KEY"],aws_secret_access_key=c.env["SECRET_KEY"],
        config=Config(signature_version="s3v4",s3={"addressing_style":"path","payload_signing_enabled":True},
                      retries={"max_attempts":0},read_timeout=10))

def boot(c):
    for i in range(11): c.start(i)
    until(lambda: http("/readyz")==b"")
    until(lambda: b"titan_live_disks 7" in http("/metrics"))
    return client(c)

def expect(code,fn):
    try: fn()
    except ClientError as e:
        assert e.response["ResponseMetadata"]["HTTPStatusCode"]==code,e
        return
    raise AssertionError(f"expected {code}")

def api(c):
    s=boot(c)
    def create(i):
        target=url+"/ticks/atomic"
        body=str(i).encode()
        req=AWSRequest(method="PUT",url=target,data=body,headers={"If-None-Match":"*"})
        creds=Credentials(c.env["ACCESS_KEY"],c.env["SECRET_KEY"])
        S3SigV4Auth(creds,"s3","us-east-1").add_auth(req)
        try:
            with urllib.request.urlopen(urllib.request.Request(target,body,dict(req.headers),method="PUT"),timeout=10) as resp:
                return resp.status
        except urllib.error.HTTPError as e:
            return e.code
    with ThreadPoolExecutor(max_workers=6) as pool:
        codes=list(pool.map(create,range(6)))
    assert sorted(codes)==[200]+[412]*5,codes
    assert s.get_object(Bucket="ticks",Key="atomic")["Body"].read()==str(codes.index(200)).encode()
    print("PASS six concurrent create-only writes, one winner",flush=True)
    obj=dict(Bucket="ticks",Key="nifty/20 dec +&.bin")
    try: http("/ticks/test")
    except urllib.error.HTTPError as e: assert e.code==403
    else: raise AssertionError("unsigned request succeeded")
    def get(**kw): return s.get_object(**obj,**kw)["Body"].read()
    def put(data,mode="replica"):
        return s.put_object(**obj,Body=data,Metadata={"titan-codec":mode})["VersionId"]
    first=put(b"abcdefg")
    assert get()==b"abcdefg"
    assert get(Range="bytes=1-3")==b"bcd"
    assert get(Range="bytes=-2")==b"fg"
    head=s.head_object(**obj)
    assert head["ContentLength"]==7 and head["VersionId"]==first,head
    put(b"")
    assert get()==b""
    assert get(VersionId=first)==b"abcdefg"
    assert s.delete_object(**obj)["DeleteMarker"]
    expect(404,get)
    assert get(VersionId=first)==b"abcdefg"
    u=s.create_multipart_upload(**obj)["UploadId"]
    parts=[]
    for i,body in enumerate((b"left",b"right"),1):
        etag=s.upload_part(**obj,UploadId=u,PartNumber=i,Body=body)["ETag"]
        parts.append({"ETag":etag,"PartNumber":i})
    expect(400,lambda:s.complete_multipart_upload(**obj,UploadId=u,MultipartUpload={"Parts":parts[::-1]}))
    s.complete_multipart_upload(**obj,UploadId=u,MultipartUpload={"Parts":parts})
    assert get()==b"leftright"
    u=s.create_multipart_upload(**obj)["UploadId"]
    s.abort_multipart_upload(**obj,UploadId=u)
    expect(404,lambda:s.upload_part(**obj,UploadId=u,PartNumber=1,Body=b"foo"))
    print("PASS signed PUT GET HEAD DELETE, ranges, empty objects, versions, multipart and abort",flush=True)
    data=bytes(range(256))*128+bytes(13)
    v=put(data,"rs42")
    h=hashlib.sha256(("/ticks/"+obj["Key"]).encode()).hexdigest()
    def locations():
        leader=c.leader()-1
        result=c.probe(leader,"locations",f"v/{h}/{v}")
        return [(int(a.split(":")[1])-BASE,b,d) for a,b,d in map(str.split,result.splitlines())]
    before=locations()
    assert len(before)==6
    node,index,checksum=before[0]
    c.probe(node,"corrupt",v+"/"+index)
    assert get()==data
    until(lambda:c.probe(node,"fetch",v+"/"+index)==checksum)
    print("PASS metadata checksum detected and repaired a self-consistent corrupt shard",flush=True)
    t=time.monotonic()
    c.stop(node)
    assert get()==data
    until(lambda:node not in [a for a,_,_ in locations()])
    print(f"PASS automatic rebalance to spare in {time.monotonic()-t:.3f}s",flush=True)
    live=locations()
    for n,_,_ in live[:2]: c.stop(n)
    assert get()==data
    c.stop(live[2][0])
    expect(503,get)
    expect(503,lambda:put(data,"rs42"))
    for n,_,_ in live[3:5]:c.stop(n)
    until(lambda:b"titan_live_disks 1\n" in http("/metrics"))
    expect(503,lambda:put(b"minority"))
    print("PASS two lost shards, fail closed at three, failed replicated write below quorum",flush=True)
if __name__=="__main__": run(api)

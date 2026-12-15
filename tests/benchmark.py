"""Closed-loop S3 benchmark. Run outside CTest on an otherwise idle host."""
import concurrent.futures as futures
import hashlib
import json
import math
import os
import time
from cluster import run
from api import boot, http

count=int(os.getenv("SAMPLES","120"))
clients=int(os.getenv("CLIENTS","4"))
size=int(os.getenv("BYTES","65536"))
payload=hashlib.shake_256(b"TITAN deterministic benchmark").digest(size)

def sample(pool,fn):
    def timed(i):
        start=time.perf_counter_ns()
        fn(i)
        return (time.perf_counter_ns()-start)/1e6
    start=time.perf_counter()
    values=sorted(pool.map(timed,range(count)))
    elapsed=time.perf_counter()-start
    return dict(ops_s=round(count/elapsed,2),MiB_s=round(count*size/elapsed/2**20,2),
                **{f"p{p}_ms":round(values[math.ceil(count*p/100)-1],3) for p in [50,95,99,100]})

def metric(name):
    return next(int(line.split()[1]) for line in http("/metrics").decode().splitlines()
                if line.startswith("titan_"+name+" "))

def benchmark(c):
    s=boot(c)
    print(json.dumps(dict(samples=count,clients=clients,bytes=size)),flush=True)
    with futures.ThreadPoolExecutor(max_workers=clients) as pool:
        for mode in ["replica","rs42"]:
            def key(i): return dict(Bucket="bench",Key=f"{mode}/{i}")
            def write(i):
                s.put_object(**key(i),Body=payload,Metadata={"titan-codec":mode})
            def read(i):
                if s.get_object(**key(i))["Body"].read()!=payload: raise RuntimeError("mismatch")
            for i in range(-4,0): write(i);read(i)
            before=metric("shard_bytes_written_total")
            put=sample(pool,write)
            ratio=(metric("shard_bytes_written_total")-before)/(count*size)
            get=sample(pool,read)
            print(json.dumps(dict(codec=mode,PUT=put,GET=get,shard_ratio=ratio)),flush=True)
if __name__=="__main__":run(benchmark)

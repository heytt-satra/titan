"""Process-level integration harness. Every node gets a distinct database and port."""
import os, pathlib, subprocess, tempfile, time, signal, sys

BUILD = pathlib.Path(sys.argv[1]).resolve()
BASE = int(os.getenv("TEST_BASE", "25300"))
def addr(i):
    return f"127.0.0.1:{BASE+i}"

def until(fn, timeout=15):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        try:
            value = fn()
            if value:
                return value
        except (OSError, subprocess.CalledProcessError):
            pass
        time.sleep(.12)
    raise AssertionError(f"timeout waiting for {fn}")

class Cluster:
    def __init__(self, path):
        self.path = pathlib.Path(path)
        self.ps = {}
        self.env = dict(os.environ, TITAN_CLUSTER_KEY="local-test-cluster-secret",
                        META=",".join(map(addr, range(3))),
                        DISKS=",".join(map(addr, range(3,10))),
                        ACCESS_KEY="tester", SECRET_KEY="only-for-integration-tests",
                        HTTP_PORT=str(BASE+10))
    def start(self, i):
        role = "meta" if i<3 else "disk" if i<10 else "gateway"
        env = dict(self.env, NODE_ID=addr(i), LISTEN=addr(i), DATA_DIR=str(self.path/str(i)))
        with open(self.path/f"{i}.log","ab") as log:
            self.ps[i]=subprocess.Popen([BUILD/f"titan-{role}"],env=env,stdout=log,stderr=log)
    def stop(self, i):
        p=self.ps.pop(i)
        p.kill()
        p.wait(timeout=5)
    def probe(self, i, op="status", *args):
        return subprocess.check_output([BUILD/"probe",op,addr(i),*args],env=self.env,
                                       stderr=subprocess.DEVNULL,timeout=3).decode()
    def leader(self, exclude=()):
        for i in range(3):
            if i in self.ps and i not in exclude:
                try:
                    if self.probe(i).startswith("1 "):
                        return i+1
                except subprocess.CalledProcessError:
                    pass
        return None
    def close(self):
        for i in list(self.ps):
            self.stop(i)
    def logs(self):
        for log in self.path.glob("*.log"):
            print(log.name,log.read_text()[-1200:])

def raft(c):
    for i in range(3): c.start(i)
    first=until(c.leader)-1
    until(lambda:c.probe(first,"put","test","one")=="" )
    assert c.probe(first,"read","test")=="one"
    c.stop(first)
    second=until(c.leader)-1
    assert c.probe(second,"read","test")=="one"
    c.probe(second,"put","test","two")
    c.start(first)
    until(lambda:int(c.probe(first).split()[2])>=4)
    for i in range(3): c.stop(i)
    for i in range(3): c.start(i)
    current=until(c.leader)-1
    assert c.probe(current,"read","test")=="two"
    for i in range(3):
        if i!=current: c.stop(i)
    for op,args in [("read",[]),("put",["unsafe"])]:
        try: c.probe(current,op,"test",*args)
        except subprocess.CalledProcessError: continue
        raise AssertionError("minority served request")
    print("PASS leader crash, catch-up, full restart and minority refusal")

def run(test):
    with tempfile.TemporaryDirectory(prefix="titan-test-") as path:
        c=Cluster(path)
        try: test(c)
        except BaseException:
            c.logs()
            raise
        finally: c.close()

if __name__=="__main__": run(raft)

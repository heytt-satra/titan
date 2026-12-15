"""Cut all six directed TCP links independently without host firewall changes."""
import asyncio
import threading
import time
import subprocess
from cluster import addr, BASE, run, until

class Links:
    def __init__(self):
        self.loop = asyncio.new_event_loop()
        self.closed = set()
        self.active = {}
        self.thread = threading.Thread(target=self.loop.run_forever, daemon=True)
        self.thread.start()
        self.submit(self.listen())

    def submit(self, task):
        return asyncio.run_coroutine_threadsafe(task,self.loop).result(timeout=5)

    async def listen(self):
        self.servers=[]
        for a in range(3):
            for b in range(3):
                if a==b: continue
                self.servers.append(await asyncio.start_server(
                    lambda r,w,x=a,y=b:self.forward(x,y,r,w),
                    "127.0.0.1", BASE+20+3*a+b))

    async def forward(self,a,b,r,w):
        if a in self.closed or b in self.closed:
            w.close()
            return
        async def copy(src,dst):
            while data:=await src.read(65536):
                dst.write(data)
                await dst.drain()
        try:
            other,back=await asyncio.open_connection("127.0.0.1",BASE+b)
        except OSError:
            w.close()
            return
        self.active[w]=(a,b,back)
        tasks=[asyncio.create_task(copy(r,back)),asyncio.create_task(copy(other,w))]
        await asyncio.wait(tasks,return_when=asyncio.FIRST_COMPLETED)
        for task in tasks: task.cancel()
        await asyncio.gather(*tasks,return_exceptions=True)
        self.active.pop(w,None)
        w.close()
        back.close()

    async def isolate(self,nodes):
        self.closed=nodes
        for w,(a,b,back) in list(self.active.items()):
            if a in nodes or b in nodes:
                w.close()
                back.close()

    async def stop(self):
        await self.isolate(set(range(3)))
        for server in self.servers:
            server.close()
            await server.wait_closed()
        await asyncio.sleep(.1)

def partition(c):
    net=Links()
    try:
        for i in range(3):
            c.env["META"]=",".join(addr(j if i==j else 20+3*i+j) for j in range(3))
            c.start(i)
        old=until(c.leader)-1
        c.probe(old,"put","k","before")
        net.submit(net.isolate({old}))
        start=time.monotonic()
        new=until(lambda:c.leader([old]))-1
        c.probe(new,"put","k","majority")
        elapsed=time.monotonic()-start
        for op,args in [("read",[]),("put",["minority"])]:
            try: c.probe(old,op,"k",*args)
            except subprocess.CalledProcessError: continue
            raise AssertionError("isolated leader served traffic")
        net.submit(net.isolate(set()))
        until(lambda:c.probe(old).startswith("0 "))
        assert c.probe(new,"read","k")=="majority"
        until(lambda:c.probe(old).split()[2]==c.probe(new).split()[2])
        c.stop(new)
        elected=until(c.leader)-1
        assert c.probe(elected,"read","k")=="majority"
        print(f"PASS partition, minority rejection, divergent log repair, second failover. Majority write after {elapsed:.3f}s")
    finally:
        net.submit(net.stop())
        net.loop.call_soon_threadsafe(net.loop.stop)
        net.thread.join()
        net.loop.close()

if __name__=="__main__":run(partition)

import time
class Pt:
    __slots__=("x","y")
    def __init__(s,x,y): s.x=x; s.y=y
    def len2(s): return s.x*s.x+s.y*s.y
t0=time.time(); s=""
for _ in range(200000): s=s+"x"
t1=time.time(); print("concat200k",int((t1-t0)*1000),"ms")
sb=[]
for i in range(2000000): sb.append("x")
t2=time.time(); print("builder2M",int((t2-t1)*1000),"ms")
m={}
for i in range(1000000): m[f"key{i}"]=i
hits=0
for i in range(1000000):
    if m.get(f"key{i}",-1)==i: hits+=1
t3=time.time(); print("map1M",int((t3-t2)*1000),"ms")
acc=0.0
for i in range(10000000):
    p=Pt(1.5,2.5); acc+=p.len2()
t4=time.time(); print("alloc10M",int((t4-t3)*1000),"ms")
xs=[]; seed=12345
for i in range(2000000):
    seed=(seed*1103515245+12345)%2147483648; xs.append(seed)
total=0
for i in range(len(xs)): total+=xs[i]%7
so=sorted(xs)
t5=time.time(); print("arr2M",int((t5-t4)*1000),"ms")
line="alpha,beta,gamma,delta,epsilon,zeta,eta,theta"; cnt=0
for _ in range(500000): cnt+=len(line.split(","))
t6=time.time(); print("split500k",int((t6-t5)*1000),"ms")

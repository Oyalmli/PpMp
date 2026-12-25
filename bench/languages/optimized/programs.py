import sys
def words():
    from collections import Counter
    c=Counter(sys.stdin.buffer.read().split());print(len(c));print(max(c.values()))
def sort():
    # counts each value, and writes it out as often
    from itertools import chain,repeat
    s=42;count=bytearray(2147484)
    for _ in range(3000000):
        s=(s*1103515245+12345)&2147483647;count[s//1000]+=1
    a=list(chain.from_iterable(map(repeat,range(len(count)),count)));print(sum(k*sum(a[k::7]) for k in range(1,7)))
def queens():
    def go(c,l,r):
        f=~(c|l|r)&4095;n=0
        while f:
            b=f&-f;f^=b;d=c|b
            n+=1 if d==4095 else go(d,(l|b)<<1,(r|b)>>1)
        return n
    print(go(0,0,0))
def floyd():
    # a row is one number with 12 bits for each distance, the top bit spare
    d=[sum(((i*400+j)*7919%1009+1)<<12*j for j in range(400)) for i in range(400)]
    ones=sum(1<<12*j for j in range(400));H=ones<<11
    for k in range(400):
        q=d[k];s=12*k
        for i,a in enumerate(d):
            b=q+(a>>s&2047)*ones
            m=(a|H)-b&H
            if m:d[i]=a^(a^b)&m-(m>>11)
    print(sum(a>>12*j&2047 for a in d for j in range(400)))
def life():
    N=16384;F=(1<<N)-1;s=42;w=0;t=[]
    for i in range(N):
        s=(s*1103515245+12345)&2147483647;t.append('1' if s//1000%3==0 else '0')
    w=int(''.join(t),2)
    for _ in range(400):
        # the row with its ends repeated, so that every rotation is one shift
        e=(w<<129|w>>N-129)|(w&(1<<129)-1)<<N+129
        a=e>>130;b=e>>128;c=e>>257;d=e>>1;g=e>>256;f=e>>258;h=e>>2
        x=a^b;s1=x^c;c1=a&b|x&c;y=d^g;s2=y^f;c2=d&g|y&f;s3=e^h;c3=e&h;z=s1^s2;c4=s1&s2|z&s3
        w=(c1^c2^c3^c4)&((z^s3)|w)&F;w&=~(c1&c2|c3&c4)
    print(w.bit_count())
def lcs():
    s=42;M=[0]*4;F=(1<<3000)-1;V=F
    for i in range(3000):
        s=(s*1103515245+12345)&2147483647;M[s//1000&3]|=1<<i
    for _ in range(3000):
        s=(s*1103515245+12345)&2147483647;U=V&M[s//1000&3];V=(V+U|V-U)&F
    print(3000-V.bit_count())
def collatz():
    L=[0]*600000;L[1]=1
    for i in range(2,600000):
        if i&1:
            n=i+(i+1>>1);k=2   # 3i+1 and the halving after it
            while n>=i:
                if n&1:n+=n+1>>1;k+=2
                else:n>>=1;k+=1
            L[i]=k+L[n]
        else:L[i]=L[i>>1]+1
    print(max(L))
def sieve():
    from itertools import compress
    N=5000000;c=bytearray(b'\1')*N;c[0]=0
    for i in range(1,1581):
        if c[i]:
            j=2*i*(i+1);q=2*i+1;c[j::q]=bytes(len(range(j,N,q)))
    print(2+sum(compress(range(1,2*N,2),c)))
def pi():
    # one long number holds 1024 random ones, 128 bits for each, so one step makes the next 1024
    from itertools import islice
    A=6364136223846793005;C=1442695040888963407;M=2**64-1;K=1024;s=42;T=[0]*1024;a=1;c=0;S=0
    for i in range(1024):s=s*A+C&M;T[i]=s>>32
    ones=sum(1<<128*i for i in range(K));low=ones*M
    for i in range(K):s=s*A+C&M;S|=s<<128*i;a=a*A&M;c=c*A+C&M
    c*=ones;n=0;left=6000000
    while left:
        h=memoryview(S.to_bytes(16*K,'little')).cast('I')[1::4].tolist();S=S*a+c&low   # only the upper halves
        if left<K:del h[left:]
        left-=len(h);h=iter(h)
        for u,v in zip(h,h):
            i=u&1023;x=T[i]>>2;T[i]=u
            i=v&1023;y=T[i]>>2;T[i]=v
            if x*x+y*y<1152921504606846976:n+=1
    print(n)
def startup():print(0)
globals()[sys.argv[1]]()

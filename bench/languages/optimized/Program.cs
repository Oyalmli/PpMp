using System; using System.IO; using System.Numerics; using System.Runtime.InteropServices; using System.Runtime.CompilerServices;
static unsafe class P {
  static uint Rnd(uint s)=>s*1103515245u+12345u&0x7fffffff;
  static void Words(){
    var ms=new MemoryStream(1<<23);using(var i=Console.OpenStandardInput())i.CopyTo(ms,1<<20);var b=ms.GetBuffer().AsSpan(0,(int)ms.Length);
    var K=new ulong[65536];var C=new int[65536];int distinct=0,most=0;ulong key=0;
    void Add(ulong key){int h=(int)(key*0x9e3779b97f4a7c15UL>>48);while(K[h]!=key){if(K[h]==0){K[h]=key;distinct++;break;}h=h+1&65535;}int n=++C[h];if(n>most)most=n;}
    foreach(byte c in b){if(c>32){key=key<<8|c;continue;}if(key!=0){Add(key);key=0;}}
    if(key!=0)Add(key);
    Console.WriteLine($"{distinct}\n{most}");
  }
  // Counts each value, and stores it 4 times whatever its count is, as few need more.
  static void Store(byte[] count,uint[] a){
    fixed(uint* start=a){uint* p=start;for(uint v=0;v<(uint)count.Length;v++){uint n=count[v];p[0]=v;p[1]=v;p[2]=v;p[3]=v;if(n>4)for(uint i=4;i<n;i++)p[i]=v;p+=n;}}
  }
  static void Sort(){
    const int N=3000000;var count=new byte[2147484];var a=new uint[N+4];uint s=42;
    for(int i=0;i<N;i++){s=Rnd(s);count[s/1000]++;}
    Store(count,a);
    ulong t=0;int k=0;for(;k+7<=N;k+=7)t+=a[k+1]+2*a[k+2]+3*a[k+3]+4*a[k+4]+5*a[k+5]+6*a[k+6];for(;k<N;k++)t+=(ulong)a[k]*(ulong)(k%7);
    Console.WriteLine(t);
  }
  static int Go(int c,int l,int r){if(c==4095)return 1;int n=0;for(int f=~(c|l|r)&4095;f!=0;f&=f-1){int b=f&-f;n+=Go(c|b,(l|b)<<1,(r|b)>>1);}return n;}
  static void Relax(Span<short> a,Span<short> b,short d){
    var va=MemoryMarshal.Cast<short,Vector<short>>(a);var vb=MemoryMarshal.Cast<short,Vector<short>>(b);var vd=new Vector<short>(d);
    for(int j=0;j<va.Length;j++)va[j]=Vector.Min(va[j],vd+vb[j]);
    for(int j=va.Length*Vector<short>.Count;j<a.Length;j++)a[j]=Math.Min(a[j],(short)(d+b[j]));
  }
  static void Relax4(short* a,short* b,short* d){
    int n=Vector<short>.Count;Vector<short> w=new(d[0]),x=new(d[1]),y=new(d[2]),z=new(d[3]);
    for(int j=0;j<400;j+=n){ // 400 is a whole number of vectors
      Vector<short> L(short* p)=>Unsafe.ReadUnaligned<Vector<short>>(p+j);
      Unsafe.WriteUnaligned(a+j,Vector.Min(L(a),Vector.Min(Vector.Min(w+L(b),x+L(b+400)),Vector.Min(y+L(b+800),z+L(b+1200)))));
    }
  }
  static void Floyd(){
    var d=new short[160000];for(int i=0;i<d.Length;i++)d[i]=(short)(i*7919%1009+1);
    for(int k=0;k<400;k+=4){ // by way of 4 towns at once, after the rows of these 4
      for(int m=k;m<k+4;m++)for(int i=k;i<k+4;i++)if(i!=m)Relax(d.AsSpan(i*400,400),d.AsSpan(m*400,400),d[i*400+m]);
      fixed(short* p=d)for(int i=0;i<400;i++)if(i/4!=k/4)Relax4(p+i*400,p+k*400,p+i*400+k);
    }
    long t=0;foreach(short x in d)t+=x;Console.WriteLine(t);
  }
  static void Step(ulong* w,ulong* o){
    int n=Vector<ulong>.Count;
    for(int i=3;i<259;i+=n){
      Vector<ulong> L(int k)=>Unsafe.ReadUnaligned<Vector<ulong>>(w+i+k);
      Vector<ulong> p=L(0),m1=L(-1),m2=L(-2),q1=L(1),q2=L(2);
      var a=p>>>1|q1<<63;var b=p<<1|m1>>>63;var e=q2<<1|q1>>>63;var f=q2>>>1|L(3)<<63;var g=m2>>>1|m1<<63;var h=m2<<1|L(-3)>>>63;
      var x=a^b;var s1=x^q2;var c1=a&b|x&q2;var y=m2^e;var s2=y^f;var c2=m2&e|y&f;var s3=g^h;var c3=g&h;var z=s1^s2;var ones=z^s3;var c4=s1&s2|z&s3;
      Unsafe.WriteUnaligned(o+i,(c1^c2^c3^c4)&~(c1&c2|c3&c4)&(ones|p));
    }
    Wrap(o);
  }
  static void Wrap(ulong* o){for(int i=0;i<3;i++){o[i]=o[256+i];o[259+i]=o[3+i];}}
  static void Life(){
    ulong* a=stackalloc ulong[270],b=stackalloc ulong[270];uint s=42;for(int i=0;i<270;i++)a[i]=0;
    for(int i=0;i<16384;i++){s=Rnd(s);if(s/1000%3==0)a[3+i/64]|=1ul<<i;}Wrap(a);
    for(int k=0;k<200;k++){Step(a,b);Step(b,a);}
    int t=0;for(int i=3;i<259;i++)t+=BitOperations.PopCount(a[i]);Console.WriteLine(t);
  }
  static void Row(ulong[] V,ulong[] m){ulong c=0;for(int j=0;j<V.Length&&j<m.Length;j++){ulong v=V[j],u=v&m[j],s=v+u+c;c=(v&u|(v|u)&~s)>>63;V[j]=s|v&~u;}}
  static void Lcs(){
    var M=new ulong[4][];for(int i=0;i<4;i++)M[i]=new ulong[47];uint s=42;for(int i=0;i<3000;i++){s=Rnd(s);M[s/1000%4][i/64]|=1ul<<i;}
    var V=new ulong[47];Array.Fill(V,ulong.MaxValue);for(int i=0;i<3000;i++){s=Rnd(s);Row(V,M[s/1000%4]);}
    int n=0;foreach(var v in V)n+=BitOperations.PopCount(~v);Console.WriteLine(n);
  }
  static int Odd(int i,ushort[] L){ulong n=(ulong)i;int k=0;do{n=3*n+1;int z=BitOperations.TrailingZeroCount(n);n>>=z;k+=z+1;}while(n>=(ulong)i);return k+L[n];}
  static void Collatz(){var L=new ushort[600000];L[1]=1;int best=1;for(int j=1;j<300000;j++){int k=L[j]+1;L[2*j]=(ushort)k;if(k>best)best=k;k=Odd(2*j+1,L);L[2*j+1]=(ushort)k;if(k>best)best=k;}Console.WriteLine(best);}
  static int Strike(byte* c,int j,int q,int n){for(;j<n;j+=q)c[j]=0;return j;}
  static long Total(byte* c,int n,int lo){long s=0,k=0;for(int i=0;i<n;i++){int y=c[i];k+=y;s+=y*i;}return 2*s+k*(2L*lo+1);}
  static void Sieve(){
    const int N=5000000,S=65536;byte* c=stackalloc byte[S],small=stackalloc byte[1600];new Span<byte>(small,1600).Fill(1);var p=new int[500];var at=new int[500];int np=0;long t=2;
    for(int i=1;i<1581;i++)if(small[i]!=0){int q=2*i+1;p[np]=q;at[np++]=2*i*(i+1);Strike(small,2*i*(i+1),q,1600);}
    for(int lo=0;lo<N;lo+=S){int n=Math.Min(S,N-lo);new Span<byte>(c,S).Fill(1);for(int k=0;k<np;k++)at[k]=Strike(c,at[k]-lo,p[k],n)+lo;if(lo==0)c[0]=0;t+=Total(c,n,lo);}
    Console.WriteLine(t);
  }
  static ulong Next(ulong s)=>s*6364136223846793005ul+1442695040888963407ul;
  static ulong Four(ulong s)=>s*18108194425815612945ul+7401132627792533940ul; // the number four later
  static ulong Take(ulong* T,ulong s){ulong* p=T+(s>>32&1023);ulong old=*p;*p=s;return old>>34;}
  [MethodImpl(MethodImplOptions.AggressiveOptimization)] static int Points(ulong* T,ulong a){
    ulong b=Next(a),c=Next(b),d=Next(c);int n=0;
    for(int i=0;i<1500000;i++){
      ulong x=Take(T,a),y=Take(T,b);n+=(int)(x*x+y*y-(1ul<<60)>>63);
      x=Take(T,c);y=Take(T,d);n+=(int)(x*x+y*y-(1ul<<60)>>63);
      a=Four(a);b=Four(b);c=Four(c);d=Four(d);
    }
    return n;
  }
  static void Pi(){ulong* T=stackalloc ulong[1024];ulong s=42;for(int i=0;i<1024;i++)T[i]=s=Next(s);Console.WriteLine(Points(T,Next(s)));}
  static void Main(string[] a){switch(a[0]){case "words":Words();break;case "sort":Sort();break;case "queens":Console.WriteLine(Go(0,0,0));break;case "floyd":Floyd();break;case "life":Life();break;case "lcs":Lcs();break;case "collatz":Collatz();break;case "sieve":Sieve();break;case "pi":Pi();break;default:Console.WriteLine(0);break;}}
}

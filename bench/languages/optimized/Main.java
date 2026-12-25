import java.util.Arrays;
public class Main {
  static int rnd(int s){return s*1103515245+12345&0x7fffffff;}
  static void words() throws Exception{
    byte[] b=System.in.readAllBytes();long[] K=new long[65536];int[] C=new int[65536];int distinct=0,most=0;long key=0;
    for(int i=0;i<=b.length;i++){
      int c=i<b.length?b[i]:10;if(c>32){key=key<<8|c;continue;}if(key==0)continue;
      int h=(int)(key*0x9e3779b97f4a7c15L>>>48);
      while(K[h]!=key){if(K[h]==0){K[h]=key;distinct++;break;}h=h+1&65535;}
      int n=++C[h];if(n>most)most=n;key=0;
    }
    System.out.println(distinct+"\n"+most);
  }
  // Counts each value, and stores it 4 times whatever its count is, as few need more.
  static void count(byte[] count,int N){int s=42;for(int i=0;i<N;i++){s=rnd(s);count[s/1000]++;}}
  static void store(byte[] count,int[] a){
    for(int v=0,at=0;v<count.length;v++){int n=count[v];a[at]=v;a[at+1]=v;a[at+2]=v;a[at+3]=v;if(n>4)for(int i=at+4;i<at+n;i++)a[i]=v;at+=n;}
  }
  static void sort(){
    int N=3000000;byte[] count=new byte[2147484];int[] a=new int[N+4];count(count,N);store(count,a);
    long t=0;int i=0;for(;i+7<=N;i+=7)t+=a[i+1]+2*a[i+2]+3*a[i+3]+4*a[i+4]+5*a[i+5]+6*a[i+6];for(;i<N;i++)t+=(long)a[i]*(i%7);
    System.out.println(t);
  }
  static int go(int c,int l,int r){if(c==4095)return 1;int n=0;for(int f=~(c|l|r)&4095;f!=0;f&=f-1){int b=f&-f;n+=go(c|b,(l|b)<<1,(r|b)>>1);}return n;}
  static void relax(int[] a,int[] b,int d){for(int j=0;j<a.length;j++)a[j]=Math.min(a[j],d+b[j]);}
  static void floyd(){
    int[][] d=new int[400][400];for(int i=0;i<160000;i++)d[i/400][i%400]=i*7919%1009+1;
    for(int k=0;k<400;k++)for(int i=0;i<400;i++)if(i!=k)relax(d[i],d[k],d[i][k]); // by way of 4 towns at once takes longer here
    long t=0;for(int[] r:d)for(int x:r)t+=x;System.out.println(t);
  }
  static void step(long[] w,long[] o){
    for(int i=3;i<259;i++){
      long p=w[i],m1=w[i-1],m2=w[i-2],q1=w[i+1],q2=w[i+2];
      long a=p>>>1|q1<<63,b=p<<1|m1>>>63,e=q2<<1|q1>>>63,f=q2>>>1|w[i+3]<<63,g=m2>>>1|m1<<63,h=m2<<1|w[i-3]>>>63;
      long x=a^b,s1=x^q2,c1=a&b|x&q2,y=m2^e,s2=y^f,c2=m2&e|y&f,s3=g^h,c3=g&h,z=s1^s2,ones=z^s3,c4=s1&s2|z&s3;
      o[i]=(c1^c2^c3^c4)&~(c1&c2|c3&c4)&(ones|p);
    }
    wrap(o);
  }
  static void wrap(long[] o){for(int i=0;i<3;i++){o[i]=o[256+i];o[259+i]=o[3+i];}}
  static void life(){
    long[] a=new long[262],b=new long[262];int s=42;for(int i=0;i<16384;i++){s=rnd(s);if(s/1000%3==0)a[3+i/64]|=1L<<i;}wrap(a);
    for(int k=0;k<200;k++){step(a,b);step(b,a);}
    int t=0;for(int i=3;i<259;i++)t+=Long.bitCount(a[i]);System.out.println(t);
  }
  static int row(long[] V,long[] m,int W){long c=0;for(int j=0;j<W;j++){long v=V[j],u=v&m[j],s=v+u+c;c=((v&u)|((v|u)&~s))>>>63;V[j]=s|v&~u;}return 0;}
  static void lcs(){
    int W=47,s=42;long[][] M=new long[4][W];for(int i=0;i<3000;i++){s=rnd(s);M[s/1000%4][i/64]|=1L<<i;}
    long[] V=new long[W];Arrays.fill(V,-1);for(int i=0;i<3000;i++){s=rnd(s);row(V,M[s/1000%4],W);}
    int n=0;for(long v:V)n+=Long.bitCount(~v);System.out.println(n);
  }
  static int odd(int i,char[] L){long n=i;int k=0;do{n=3*n+1;int z=Long.numberOfTrailingZeros(n);n>>>=z;k+=z+1;}while(n>=i);return k+L[(int)n];}
  static void collatz(){char[] L=new char[600000];L[1]=1;int best=1;for(int j=1;j<300000;j++){int k=L[j]+1;L[2*j]=(char)k;if(k>best)best=k;k=odd(2*j+1,L);L[2*j+1]=(char)k;if(k>best)best=k;}System.out.println(best);}
  static int strike(byte[] c,int j,int q,int n){for(;j<n;j+=q)c[j]=1;return j;}
  static void sieve(){
    int N=5000000,S=65536,np=0;byte[] c=new byte[S],small=new byte[1600];int[] p=new int[500],at=new int[500];long t=2;
    for(int i=1;i<1581;i++)if(small[i]==0){int q=2*i+1;p[np]=q;at[np++]=2*i*(i+1);strike(small,2*i*(i+1),q,1600);}
    for(int lo=0;lo<N;lo+=S){
      int n=Math.min(S,N-lo);Arrays.fill(c,(byte)0);for(int k=0;k<np;k++)at[k]=strike(c,at[k]-lo,p[k],n)+lo;if(lo==0)c[0]=1;
      t+=total(c,n,lo);
    }
    System.out.println(t);
  }
  static long total(byte[] c,int n,int lo){long s=0,k=0;for(int i=0;i<n;i++){int y=c[i]^1;k+=y;s+=y*i;}return 2*s+k*(2L*lo+1);}
  static long next(long s){return s*6364136223846793005L+1442695040888963407L;}
  static long four(long s){return s*-338549647893938671L+7401132627792533940L;} // the number four later
  static long take(long[] T,long s){int i=(int)(s>>>32)&1023;long old=T[i];T[i]=s;return old>>>34;}
  // In small pieces, so that Java compiles it early.
  static int points(long[] T,long[] s,int k){
    long a=s[0],b=s[1],c=s[2],d=s[3];int n=0;
    for(int i=0;i<k;i++){
      long x=take(T,a),y=take(T,b);n+=(int)(x*x+y*y-(1L<<60)>>>63);
      x=take(T,c);y=take(T,d);n+=(int)(x*x+y*y-(1L<<60)>>>63);
      a=four(a);b=four(b);c=four(c);d=four(d);
    }
    s[0]=a;s[1]=b;s[2]=c;s[3]=d;return n;
  }
  static void pi(){long[] T=new long[1024];long s=42;for(int i=0;i<1024;i++)T[i]=s=next(s);long[] q=new long[4];for(int i=0;i<4;i++)q[i]=s=next(s);int n=0;for(int i=0;i<15000;i++)n+=points(T,q,100);System.out.println(n);}
  public static void main(String[] a) throws Exception{switch(a[0]){case "words"->words();case "sort"->sort();case "queens"->System.out.println(go(0,0,0));case "floyd"->floyd();case "life"->life();case "lcs"->lcs();case "collatz"->collatz();case "sieve"->sieve();case "pi"->pi();default->System.out.println(0);}}
}

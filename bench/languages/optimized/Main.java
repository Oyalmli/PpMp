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
  static void pass(int[] a,int[] b,int[] at,int shift){for(int v:a)b[at[v>>>shift&2047]++]=v;}
  static void sort(){
    int N=3000000,s=42;int[] a=new int[N],b=new int[N],lo=new int[2048],hi=new int[2048];
    for(int i=0;i<N;i++){s=rnd(s);int v=s/1000;a[i]=v;lo[v&2047]++;hi[v>>>11&2047]++;}
    for(int i=0,x=0,y=0;i<2048;i++){int c=lo[i];lo[i]=x;x+=c;c=hi[i];hi[i]=y;y+=c;}
    pass(a,b,lo,0);pass(b,a,hi,11);
    long t=0;int i=0;for(;i+7<=N;i+=7)t+=(long)a[i+1]+2L*a[i+2]+3L*a[i+3]+4L*a[i+4]+5L*a[i+5]+6L*a[i+6];for(;i<N;i++)t+=(long)a[i]*(i%7);
    System.out.println(t);
  }
  static int go(int c,int l,int r){if(c==4095)return 1;int n=0;for(int f=~(c|l|r)&4095;f!=0;f&=f-1){int b=f&-f;n+=go(c|b,(l|b)<<1,(r|b)>>1);}return n;}
  static void relax(int[] a,int[] b,int d){for(int j=0;j<a.length;j++)a[j]=Math.min(a[j],d+b[j]);}
  static void floyd(){
    int[][] d=new int[400][400];for(int i=0;i<160000;i++)d[i/400][i%400]=i*7919%1009+1;
    for(int k=0;k<400;k++)for(int i=0;i<400;i++)if(i!=k)relax(d[i],d[k],d[i][k]);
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
  static void collatz(){char[] L=new char[600000];L[1]=1;int best=1;for(int i=2;i<600000;i++){int k=(i&1)==1?odd(i,L):L[i/2]+1;L[i]=(char)k;if(k>best)best=k;}System.out.println(best);}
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
  public static void main(String[] a) throws Exception{switch(a[0]){case "words"->words();case "sort"->sort();case "queens"->System.out.println(go(0,0,0));case "floyd"->floyd();case "life"->life();case "lcs"->lcs();case "collatz"->collatz();case "sieve"->sieve();default->System.out.println(0);}}
}

const P=(x)=>console.log(String(x));
const rnd=(s)=>(Math.imul(s,1103515245)+12345)&0x7fffffff;
const bits=(x)=>{x-=(x>>>1)&0x55555555;x=(x&0x33333333)+((x>>>2)&0x33333333);return Math.imul((x+(x>>>4))&0x0f0f0f0f,0x01010101)>>>24;};
function wrap(o){for(let i=0;i<5;i++){o[i]=o[512+i];o[517+i]=o[5+i];}}
function step(w,o){
  for(let i=5;i<517;i++){
    const p=w[i],m1=w[i-1],q1=w[i+1],m3=w[i-3],m4=w[i-4],q3=w[i+3],q4=w[i+4];
    const a=p>>>1|q1<<31,b=p<<1|m1>>>31,e=q4<<1|q3>>>31,f=q4>>>1|w[i+5]<<31,g=m4>>>1|m3<<31,h=m4<<1|w[i-5]>>>31;
    const x=a^b,s1=x^q4,c1=a&b|x&q4,y=m4^e,s2=y^f,c2=m4&e|y&f,s3=g^h,c3=g&h,z=s1^s2,ones=z^s3,c4=s1&s2|z&s3;
    o[i]=(c1^c2^c3^c4)&~(c1&c2|c3&c4)&(ones|p);
  }
  wrap(o);
}
function go(c,l,r){if(c===4095)return 1;let n=0;for(let f=~(c|l|r)&4095;f!==0;f&=f-1){const b=f&-f;n+=go(c|b,(l|b)<<1,(r|b)>>1);}return n;}
function relax(d,a,b,x){for(let j=0;j<400;j++){const c=x+d[b+j]|0;if(c<d[a+j])d[a+j]=c;}}
function strike(c,j,q,n){for(;j<n;j+=q)c[j]=1;return j;}
function odd(i,L){let n=i,k=0;do{
  if(n<715827882){n=3*n+1|0;const z=31-Math.clz32(n&-n);n>>>=z;k+=z+1;}
  else{n=3*n+1;k++;while(n%2===0){n/=2;k++;}}
}while(n>=i);return k+L[n];}
const all={
  startup(){P(0);},
  words(){
    const b=require("node:fs").readFileSync(0),N=65536,A=new Int32Array(N),B=new Int32Array(N),C=new Int32Array(N);let distinct=0,most=0,x=0,y=0;
    for(let i=0;i<=b.length;i++){
      const c=i<b.length?b[i]:10;if(c>32){x=x<<8|y>>>24;y=y<<8|c;continue;}if(y===0)continue;
      let h=Math.imul(Math.imul(x,0x9e3779b1)^y,0x85ebca6b);h=(h^h>>>15)&65535;
      while(A[h]!==x||B[h]!==y){if(B[h]===0){A[h]=x;B[h]=y;distinct++;break;}h=h+1&65535;}
      const n=++C[h];if(n>most)most=n;x=y=0;
    }
    P(distinct+"\n"+most);
  },
  sort(){
    const N=3000000,a=new Int32Array(N),b=new Int32Array(N),lo=new Int32Array(2048),hi=new Int32Array(2048);let s=42,t=0;
    for(let i=0;i<N;i++){s=rnd(s);const v=s/1000|0;a[i]=v;lo[v&2047]++;hi[v>>>11]++;}
    for(let i=0,x=0,y=0;i<2048;i++){let c=lo[i];lo[i]=x;x+=c;c=hi[i];hi[i]=y;y+=c;}
    for(let i=0;i<N;i++){const v=a[i];b[lo[v&2047]++]=v;}
    for(let i=0;i<N;i++){const v=b[i];a[hi[v>>>11]++]=v;}
    for(let i=0;i<N;i++)t+=a[i]*(i%7);P(t);
  },
  queens(){P(go(0,0,0));},
  floyd(){const d=new Int32Array(160000);for(let i=0;i<160000;i++)d[i]=i*7919%1009+1;for(let k=0;k<400;k++)for(let i=0;i<400;i++)relax(d,i*400,k*400,d[i*400+k]);let t=0;for(let i=0;i<160000;i++)t+=d[i];P(t);},
  life(){const a=new Int32Array(522),b=new Int32Array(522);let s=42;for(let i=0;i<16384;i++){s=rnd(s);if((s/1000|0)%3===0)a[5+(i>>5)]|=1<<i;}wrap(a);for(let k=0;k<200;k++){step(a,b);step(b,a);}let t=0;for(let i=5;i<517;i++)t+=bits(a[i]);P(t);},
  lcs(){
    const W=94,M=[0,1,2,3].map(()=>new Uint32Array(W)),V=new Uint32Array(W).fill(4294967295);let s=42;
    for(let i=0;i<3000;i++){s=rnd(s);M[(s/1000|0)&3][i>>5]|=1<<i;}
    const row=(V,m)=>{let c=0;for(let j=0;j<W;j++){const v=V[j]|0,u=v&m[j],r=(v+u|0)+c|0;c=(v&u|(v|u)&~r)>>>31;V[j]=r|v&~u;}};
    for(let i=0;i<3000;i++){s=rnd(s);row(V,M[(s/1000|0)&3]);}
    let n=0;for(const v of V)n+=bits(~v);P(n);
  },
  collatz(){const L=new Uint16Array(600000);L[1]=1;let best=1;for(let i=2;i<600000;i++){const k=i&1?odd(i,L):L[i>>1]+1;L[i]=k;if(k>best)best=k;}P(best);},
  sieve(){
    const N=5000000,S=65536,c=new Uint8Array(S),small=new Uint8Array(1600),p=[],at=[];let t=2;
    for(let i=1;i<1581;i++)if(!small[i]){p.push(2*i+1);at.push(2*i*(i+1));strike(small,2*i*(i+1),2*i+1,1600);}
    const total=(n,lo)=>{let s=0,k=0;for(let i=0;i<n;i++)if(c[i]===0){k=k+1|0;s=s+i|0;}return 2*(s>>>0)+k*(2*lo+1);};
    for(let lo=0;lo<N;lo+=S){const n=Math.min(S,N-lo);c.fill(0);for(let k=0;k<p.length;k++)at[k]=strike(c,at[k]-lo,p[k],n)+lo;if(lo===0)c[0]=1;t+=total(n,lo);}
    P(t);
  },
};
all[process.argv[2]]();

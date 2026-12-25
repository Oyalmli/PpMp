const P=(x)=>console.log(String(x));
const rnd=(s)=>(Math.imul(s,1103515245)+12345)&0x7fffffff;
const bits=(x)=>{x-=(x>>>1)&0x55555555;x=(x&0x33333333)+((x>>>2)&0x33333333);return Math.imul((x+(x>>>4))&0x0f0f0f0f,0x01010101)>>>24;};
// the upper half of a*b+c, for numbers of 32 bits
const high=(a,b,c)=>{
  const a0=a&65535,a1=a>>>16,b0=b&65535,b1=b>>>16,k=Math.imul(a1,b0)+(Math.imul(a0,b0)>>>16)|0,m=Math.imul(a0,b1)+(k&65535)|0;
  return Math.imul(a1,b1)+(k>>>16)+(m>>>16)+(Math.imul(a,b)+c>>>0<c>>>0?1:0)|0;
};
// x*x+y*y is rounded to 53 bits here, which gives the same answer
function points(T,H,L){
  let [a,b,c,d]=H,[e,f,g,h]=L,n=0;
  for(let i=0;i<1500000;i++){
    let p=a&1023,x=T[p]>>>2;T[p]=a;p=b&1023;let y=T[p]>>>2;T[p]=b;n+=+(x*x+y*y<1152921504606846976);
    p=c&1023;x=T[p]>>>2;T[p]=c;p=d&1023;y=T[p]>>>2;T[p]=d;n+=+(x*x+y*y<1152921504606846976);
    a=(Math.imul(a,2456993297)+Math.imul(e,4216142563)+high(e,2456993297,2132842932)+1723210473)|0;e=(Math.imul(e,2456993297)+2132842932)|0;
    b=(Math.imul(b,2456993297)+Math.imul(f,4216142563)+high(f,2456993297,2132842932)+1723210473)|0;f=(Math.imul(f,2456993297)+2132842932)|0;
    c=(Math.imul(c,2456993297)+Math.imul(g,4216142563)+high(g,2456993297,2132842932)+1723210473)|0;g=(Math.imul(g,2456993297)+2132842932)|0;
    d=(Math.imul(d,2456993297)+Math.imul(h,4216142563)+high(h,2456993297,2132842932)+1723210473)|0;h=(Math.imul(h,2456993297)+2132842932)|0;
  }
  return n;
}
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
function relax4(d,a,b,w,x,y,z){
  for(let j=0;j<400;j++){
    let m=d[a+j];const p=w+d[b+j]|0,q=x+d[b+400+j]|0,r=y+d[b+800+j]|0,s=z+d[b+1200+j]|0;
    if(p<m)m=p;if(q<m)m=q;if(r<m)m=r;if(s<m)m=s;d[a+j]=m;
  }
}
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
  sort(){ // counts each value, and stores it 4 times whatever its count is, as few need more
    const N=3000000,count=new Uint8Array(2147484),a=new Int32Array(N+4);let s=42,at=0,t=0,i=0;
    for(let i=0;i<N;i++){s=rnd(s);count[s/1000|0]++;}
    for(let v=0;v<count.length;v++){const n=count[v];a[at]=v;a[at+1]=v;a[at+2]=v;a[at+3]=v;if(n>4)for(let i=at+4;i<at+n;i++)a[i]=v;at=at+n|0;}
    for(;i+7<=N;i+=7)t+=a[i+1]+2*a[i+2]+3*a[i+3]+4*a[i+4]+5*a[i+5]+6*a[i+6]|0;for(;i<N;i++)t+=a[i]*(i%7);P(t);
  },
  queens(){P(go(0,0,0));},
  floyd(){const d=new Int32Array(160000);for(let i=0;i<160000;i++)d[i]=i*7919%1009+1;
    for(let k=0;k<400;k+=4){ // by way of 4 towns at once, after the rows of these 4
      for(let m=k;m<k+4;m++)for(let i=k;i<k+4;i++)relax(d,i*400,m*400,d[i*400+m]);
      for(let i=0;i<400;i++)if(i>>2!==k>>2)relax4(d,i*400,k*400,d[i*400+k],d[i*400+k+1],d[i*400+k+2],d[i*400+k+3]);
    }
    let t=0;for(let i=0;i<160000;i++)t+=d[i];P(t);},
  life(){const a=new Int32Array(522),b=new Int32Array(522);let s=42;for(let i=0;i<16384;i++){s=rnd(s);if((s/1000|0)%3===0)a[5+(i>>5)]|=1<<i;}wrap(a);for(let k=0;k<200;k++){step(a,b);step(b,a);}let t=0;for(let i=5;i<517;i++)t+=bits(a[i]);P(t);},
  lcs(){
    const W=94,M=[0,1,2,3].map(()=>new Uint32Array(W)),V=new Uint32Array(W).fill(4294967295);let s=42;
    for(let i=0;i<3000;i++){s=rnd(s);M[(s/1000|0)&3][i>>5]|=1<<i;}
    const row=(V,m)=>{let c=0;for(let j=0;j<W;j++){const v=V[j]|0,u=v&m[j],r=(v+u|0)+c|0;c=(v&u|(v|u)&~r)>>>31;V[j]=r|v&~u;}};
    for(let i=0;i<3000;i++){s=rnd(s);row(V,M[(s/1000|0)&3]);}
    let n=0;for(const v of V)n+=bits(~v);P(n);
  },
  collatz(){const L=new Uint16Array(600000);L[1]=1;let best=1;for(let j=1;j<300000;j++){let k=L[j]+1;L[2*j]=k;if(k>best)best=k;k=odd(2*j+1,L);L[2*j+1]=k;if(k>best)best=k;}P(best);},
  sieve(){
    const N=5000000,S=65536,c=new Uint8Array(S),small=new Uint8Array(1600),p=[],at=[];let t=2;
    for(let i=1;i<1581;i++)if(!small[i]){p.push(2*i+1);at.push(2*i*(i+1));strike(small,2*i*(i+1),2*i+1,1600);}
    const total=(n,lo)=>{let s=0,k=0;for(let i=0;i<n;i++)if(c[i]===0){k=k+1|0;s=s+i|0;}return 2*(s>>>0)+k*(2*lo+1);};
    for(let lo=0;lo<N;lo+=S){const n=Math.min(S,N-lo);c.fill(0);for(let k=0;k<p.length;k++)at[k]=strike(c,at[k]-lo,p[k],n)+lo;if(lo===0)c[0]=1;t+=total(n,lo);}
    P(t);
  },
  pi(){ // numbers of 64 bits in two halves, and four at a time, each from the one four before it
    const T=new Uint32Array(1024),H=new Int32Array(4),L=new Int32Array(4);let h=0,l=42;
    const next=()=>{const m=l;l=(Math.imul(m,1284865837)+4150755663)|0;h=(Math.imul(h,1284865837)+Math.imul(m,1481765933)+high(m,1284865837,4150755663)+335903614)|0;};
    for(let i=0;i<1024;i++){next();T[i]=h;}
    for(let i=0;i<4;i++){next();H[i]=h;L[i]=l;}
    P(points(T,H,L));
  },
};
all[process.argv[2]]();

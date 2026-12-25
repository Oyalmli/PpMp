use std::io::Read;
#[inline(always)] fn rnd(s:u32)->u32{s.wrapping_mul(1103515245).wrapping_add(12345)&0x7fffffff}
fn words(){
    let mut b=Vec::with_capacity(1<<23);std::io::stdin().lock().read_to_end(&mut b).unwrap();b.push(b'\n');
    let mut t=vec![(0u64,0u64);65536];let(mut distinct,mut most,mut key)=(0,0,0u64);
    for &c in &b{
        if c>b' '{key=key<<8|c as u64;continue;} if key==0{continue;}
        let mut h=(key.wrapping_mul(0x9e3779b97f4a7c15)>>48) as u16;
        loop{let e=&mut t[h as usize];if e.0==key{e.1+=1;most=most.max(e.1);break;}if e.0==0{*e=(key,1);distinct+=1;most=most.max(1);break;}h=h.wrapping_add(1);}
        key=0;
    }
    println!("{distinct}\n{most}");
}
fn sort(){ // counts each value, and stores it 4 times whatever its count is, as few need more
    const N:usize=3000000;let mut count=vec![0u8;2147484];let mut a=vec![0u32;N+4];let(mut s,mut at)=(42,0);
    for _ in 0..N{s=rnd(s);count[(s/1000) as usize]+=1;}
    for(v,&n) in count.iter().enumerate(){let n=n as usize;a[at..at+4].fill(v as u32);if n>4{a[at+4..at+n].fill(v as u32);}at+=n;}
    let w:[u32;56]=std::array::from_fn(|j|j as u32%7);let c=a[..N].chunks_exact(56);
    let mut t:u64=c.remainder().iter().enumerate().map(|(i,&v)|(i%7) as u64*v as u64).sum();
    for x in c{t+=x.iter().zip(&w).fold(0u32,|t,(&v,&w)|t.wrapping_add(v.wrapping_mul(w))) as u64;}
    println!("{t}");
}
fn go(c:u32,l:u32,r:u32)->u64{if c==4095{return 1;}let mut n=0;let mut f= !(c|l|r)&4095;while f!=0{let b=f&f.wrapping_neg();n+=go(c|b,(l|b)<<1,(r|b)>>1);f&=f-1;}n}
fn floyd(){
    let mut d:Vec<[i16;400]>=(0..400).map(|i|std::array::from_fn(|j|((i*400+j)*7919%1009+1) as i16)).collect();
    for k in (0..400).step_by(4){ // by way of 4 towns at once, after the rows of these 4
        for m in k..k+4{let row=d[m];for r in &mut d[k..k+4]{let x=r[m];for(a,b) in r.iter_mut().zip(&row){*a=(*a).min(x+b);}}}
        let[p,q,r,s]=[d[k],d[k+1],d[k+2],d[k+3]];
        for a in d.iter_mut(){let(w,x,y,z)=(a[k],a[k+1],a[k+2],a[k+3]);for j in 0..400{a[j]=a[j].min((w+p[j]).min(x+q[j]).min((y+r[j]).min(z+s[j])));}}
    }
    println!("{}",d.iter().flatten().map(|&x|x as i64).sum::<i64>());
}
fn step(w:&[u64;262],o:&mut [u64;262]){
    for(x,p) in o[3..259].iter_mut().zip(w.windows(7)){
        let(a,b,c,d)=(p[3]>>1|p[4]<<63,p[3]<<1|p[2]>>63,p[5],p[1]);
        let(e,f,g,h)=(p[5]<<1|p[4]>>63,p[5]>>1|p[6]<<63,p[1]>>1|p[2]<<63,p[1]<<1|p[0]>>63);
        let q=a^b;let(s1,c1)=(q^c,a&b|q&c);let y=d^e;let(s2,c2)=(y^f,d&e|y&f);let(s3,c3)=(g^h,g&h);
        let z=s1^s2;let(ones,c4)=(z^s3,s1&s2|z&s3);
        *x=(c1^c2^c3^c4)& !(c1&c2|c3&c4)&(ones|p[3]);
    }
    wrap(o);
}
fn wrap(o:&mut [u64;262]){for i in 0..3{o[i]=o[256+i];o[259+i]=o[3+i];}}
fn life(){
    let mut a=[0u64;262];let mut b=a;let mut s=42;
    for i in 0..16384{s=rnd(s);a[3+i/64]|=((s/1000%3==0) as u64)<<(i%64);}wrap(&mut a);
    for _ in 0..200{step(&a,&mut b);step(&b,&mut a);}
    println!("{}",a[3..259].iter().map(|x|x.count_ones()).sum::<u32>());
}
fn lcs(){
    const W:usize=47;let mut m=[[0u64;W];4];let mut s=42;for i in 0..3000{s=rnd(s);m[(s/1000%4) as usize][i/64]|=1<<(i%64);}
    let mut v=[!0u64;W];
    for _ in 0..3000{s=rnd(s);let mut c=0u64;for(x,m) in v.iter_mut().zip(&m[(s/1000%4) as usize]){let u=*x&m;let(p,c1)=x.overflowing_add(u);let(q,c2)=p.overflowing_add(c);c=(c1|c2) as u64;*x=q|(*x& !u);}}
    println!("{}",v.iter().map(|x|x.count_zeros()).sum::<u32>());
}
fn collatz(){ // two numbers at a time: 2j is one step from j
    let mut l=vec![0u16;600000];l[1]=1;let mut best=1;
    for j in 1..300000usize{
        let k=l[j]+1;l[2*j]=k;best=best.max(k);
        let i=2*j+1;let mut n=i as u64;let mut k=0;loop{n=3*n+1;let z=n.trailing_zeros();n>>=z;k+=z as u16+1;if n<i as u64{break;}}
        let k=k+l[n as usize];l[i]=k;best=best.max(k);
    }
    println!("{best}");
}
fn sieve(){
    const N:usize=5000000;const S:usize=65536;let mut small=[false;1600];let mut p=vec![];
    for i in 1..1581{if !small[i]{let q=2*i+1;p.push((q,2*i*(i+1)));for j in (2*i*(i+1)..1600).step_by(q){small[j]=true;}}}
    let mut buf=[0u8;S];let mut t=2u64;let mut lo=0;
    while lo<N{
        let n=S.min(N-lo);let c=&mut buf[..n];c.fill(1);
        for(q,at) in p.iter_mut(){let mut j=*at-lo;while j<n{c[j]=0;j+=*q;}*at=j+lo;}
        if lo==0{c[0]=0;}
        let(mut cnt,mut sum)=(0u64,0u64);for(i,&y) in c.iter().enumerate(){cnt+=y as u64;sum+=(y as u32*i as u32) as u64;}
        t+=2*sum+cnt*(2*lo as u64+1);lo+=S;
    }
    println!("{t}");
}
#[inline(always)] fn next(s:u64)->u64{s.wrapping_mul(6364136223846793005).wrapping_add(1442695040888963407)}
#[inline(always)] fn four(s:u64)->u64{s.wrapping_mul(18108194425815612945).wrapping_add(7401132627792533940)}
fn pi(){ // four random numbers at a time, each from the one four before it
    let mut t=[0u64;1024];let mut s=42;for x in &mut t{s=next(s);*x=s;}
    let mut take=|s:u64|std::mem::replace(&mut t[(s>>32&1023) as usize],s)>>34;
    let mut a=next(s);let mut b=next(a);let mut c=next(b);let mut d=next(c);let mut n=0;
    for _ in 0..1500000{
        let(x,y)=(take(a),take(b));n+=(x*x+y*y<1<<60) as u32;
        let(x,y)=(take(c),take(d));n+=(x*x+y*y<1<<60) as u32;
        a=four(a);b=four(b);c=four(c);d=four(d);
    }
    println!("{n}");
}
fn main(){match std::env::args().nth(1).unwrap().as_str(){"words"=>words(),"sort"=>sort(),"queens"=>println!("{}",go(0,0,0)),"floyd"=>floyd(),"life"=>life(),"lcs"=>lcs(),"collatz"=>collatz(),"sieve"=>sieve(),"pi"=>pi(),_=>println!("0")}}

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef int64_t I; static I A[4000000];
#define P(x) printf("%lld\n",(long long)(x))

#define F(n,e) __attribute__((noinline)) static I b##n(I x){return e;}
F(1,x+1)F(2,x*2)F(3,x-3)F(4,b2(b1(x)))F(5,b3(b4(x)))F(6,b5(x)%1000003)F(7,b1(b6(x)))
int main(){I x=1;for(I i=0;i<5000000;i++)x=b7(x);P(x);}

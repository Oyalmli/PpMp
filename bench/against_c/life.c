#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef int64_t I; static I A[4000000];
#define P(x) printf("%lld\n",(long long)(x))

int main(){I s=42;for(I i=0;i<16384;i++){s=(s*1103515245+12345)%2147483648;A[i]=!(s/1000%3);}for(I k=0;k<40;k++){for(I i=0;i<16384;i++){int d[]={129,128,127,1,16384-1,16384-127,16384-128,16384-129};I n=0;for(int q=0;q<8;q++)n+=A[(i+d[q])%16384];A[20000+i]=n==3?1:n==2?A[i]:0;}memcpy(A,A+20000,16384*8);}I t=0;for(I i=0;i<16384;i++)t+=A[i];P(t);}

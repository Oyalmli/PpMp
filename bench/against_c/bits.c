#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef int64_t I; static I A[4000000];
#define P(x) printf("%lld\n",(long long)(x))

int main(){I x=88172645,t=0;for(I i=0;i<3000000;i++){x^=x*8192%4294967296;x^=x/131072;x^=x*32%4294967296;t+=(x^x/2)%65536;}P(t);}

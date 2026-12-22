#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef int64_t I; static I A[4000000];
#define P(x) printf("%lld\n",(long long)(x))

int main(){I t=0;for(I i=0;i<3000;i++){for(I j=1;j<1001;j++)A[j]=j*7919%1009+1;__asm__ volatile("":::"memory");for(I j=1000;j;j--)t+=A[j];}P(t);}

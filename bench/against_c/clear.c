#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef int64_t I; static I A[4000000];
#define P(x) printf("%lld\n",(long long)(x))

int main(){for(I k=0;k<300;k++){memset(A,0,160000);for(I i=0;i<20000;i++)A[i]=i;for(I i=0;i<20000;i++)A[i+50000]=A[i];__asm__ volatile("":::"memory");}I t=0;for(I i=0;i<20000;i++)t+=A[50000+i];P(t);}

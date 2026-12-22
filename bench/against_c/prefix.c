#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef int64_t I; static I A[4000000];
#define P(x) printf("%lld\n",(long long)(x))

int main(){for(I i=0;i<200000;i++)A[i]=i*7919%1000003;for(I k=0;k<20;k++)for(I i=1;i<200000;i++)A[i]=(A[i-1]+A[i])%1000003;I t=0;for(I i=0;i<199900;i++)t+=A[i+100]-A[i];P(t);}

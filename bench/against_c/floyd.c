#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef int64_t I; static I A[4000000];
#define P(x) printf("%lld\n",(long long)(x))

int main(){for(I i=0;i<22500;i++)A[i]=i*7919%1009+1;for(I k=0;k<150;k++)for(I i=0;i<150;i++){I d=A[i*150+k];for(I j=0;j<150;j++){I c=d+A[k*150+j];if(A[i*150+j]>c)A[i*150+j]=c;}}I t=0;for(I i=0;i<22500;i++)t+=A[i];P(t);}

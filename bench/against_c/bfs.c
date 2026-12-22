#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef int64_t I; static I A[4000000];
#define P(x) printf("%lld\n",(long long)(x))

static void go(I d,I p){if(!A[p]){A[p]=d+1;A[1000000+A[500001]++]=p;}}
int main(){I s=42;for(I i=0;i<250000;i++){s=(s*1103515245+12345)%2147483648;A[i]=s/1000%10<2;}
for(I i=0;i<500;i++)A[i]=A[249500+i]=A[i*500]=A[i*500+499]=1;
A[501]=2;A[1000000]=501;A[500001]=1;do{I p=A[1000000+A[500000]++],d=A[p];go(d,p+1);go(d,p-1);go(d,p+500);go(d,p-500);}while(A[500000]<A[500001]);
P(A[500001]);I t=0;for(I i=0;i<250000;i++)t+=A[i];P(t);}

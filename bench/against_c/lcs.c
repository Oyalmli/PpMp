#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef int64_t I; static I A[4000000];
#define P(x) printf("%lld\n",(long long)(x))

int main(){I s=42;for(I i=1;i<3001;i++){s=(s*1103515245+12345)%2147483648;A[i]=s/1000%4;}
for(I i=1;i<1501;i++)for(I j=1;j<1501;j++){I p=i*1501+j+10000;A[p]=A[i]==A[1500+j]?A[p-1502]+1:(A[p-1]>A[p-1501]?A[p-1]:A[p-1501]);}P(A[1500*1501+1500+10000]);}

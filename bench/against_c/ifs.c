#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef int64_t I; static I A[4000000];
#define P(x) printf("%lld\n",(long long)(x))

int main(){I t=0,s=1;for(I i=0;i<5000000;i++){s=(s*1103515245+12345)%2147483648;I c=s/1000%100;t+=c<50?c<25?c<12?c<6?1:2:c<18?3:4:c<37?5:6:c<75?c<62?7:8:c<87?9:10;}P(t);}

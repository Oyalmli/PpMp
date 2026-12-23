#include <stdio.h>
#include <stdint.h>
typedef int64_t I; static I P[500000];
static I find(I x){while(P[x]!=x){I g=P[P[x]];P[x]=g;x=g;}return x;}
int main(void){for(I i=0;i<500000;i++)P[i]=i;I x=42;for(int n=400000;n;n--){x=(x*1103515245+12345)%2147483648;I a=find(x/1000%500000);x=(x*1103515245+12345)%2147483648;I b=find(x/1000%500000);P[a]=b;}
I c=0;for(I i=0;i<500000;i++)c+=P[i]==i;printf("%lld\n",(long long)c);}

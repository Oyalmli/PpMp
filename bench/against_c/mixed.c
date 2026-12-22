#include <stdio.h>
int main(){__int128 b=1;long long s=0;for(int i=0;i<60;i++){b=b*3+1000000007;s=0;for(long long j=1;j<20000;j++)s=(j*j+s)%1000003;}printf("%lld\n",s);}

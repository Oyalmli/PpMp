#include <stdio.h>
#include <stdint.h>
typedef int64_t I; static I H[200000],n;
static void push(I x){I i=++n;while(H[i/2]>x){H[i]=H[i/2];i/=2;}H[i]=x;}
static I pop(void){I top=H[1],x=H[n--],i=1;for(;;){I c=2*i;if(c<n)c+=H[c+1]<H[c];if(c>n||H[c]>=x)break;H[i]=H[c];i=c;}H[i]=x;return top;}
int main(void){H[0]=-1;I x=42;for(int k=100000;k;k--){x=(x*1103515245+12345)%2147483648;push(x/256);}I s=0;for(int k=100000;k;k--)s=(s*31+pop())%1000000007;printf("%lld\n",(long long)s);}

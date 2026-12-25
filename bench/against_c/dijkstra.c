#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef int64_t I; typedef uint64_t U;
static I seed=42; static inline I next(void){ seed=(seed*1103515245+12345)%2147483648; return seed/1000; }
static I h[400000],D[90000],W[90000],n;static void push(I x){I i=++n;while(h[i/2]>x){h[i]=h[i/2];i/=2;}h[i]=x;}
static I pop(void){I r=h[1],x=h[n--],i=1;for(;;){I c=2*i;if(c<n&&h[c+1]<h[c])c++;if(c>n||h[c]>=x)break;h[i]=h[c];i=c;}h[i]=x;return r;}
static void relax(I d,I v){d+=W[v];if(D[v]>d){D[v]=d;push(d*90000+v);}}
int main(){for(int i=0;i<90000;i++)W[i]=next()%9+1,D[i]=1000000000;D[0]=0;push(0);do{I x=pop(),v=x%90000,d=x/90000;if(D[v]==d){if(v%300)relax(d,v-1);if(v%300<299)relax(d,v+1);if(v>=300)relax(d,v-300);if(v<89700)relax(d,v+300);}}while(n);printf("%lld\n",D[89999]);}

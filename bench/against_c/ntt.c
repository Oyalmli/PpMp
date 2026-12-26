#include <stdio.h>
#define M 998244353
static long a[65536];
long pw(long b,long e){long r=1;for(;e;e/=2){if(e%2)r=r*b%M;b=b*b%M;}return r;}
int main(){for(long i=0;i<65536;i++)a[i]=((i*7919)*(i*7919)+13)%M;for(int h=32768;h;h/=2){long g=pw(3,499122176/h),w=1;for(int k=0;k<h;k++){for(int i=k;i<65536;i+=2*h){long x=a[i],y=a[i+h];a[i]=(x+y)%M;a[i+h]=(x-y+M)%M*w%M;}w=w*g%M;}}long s=0;for(long i=0;i<65536;i++)s=(s+a[i]*(i+1))%M;printf("%ld\n",s);}

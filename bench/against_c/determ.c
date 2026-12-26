#include <stdio.h>
#define M 1000000007
static long a[160][160];
long inv(long x){long r=1;for(long e=M-2;e;e/=2){if(e%2)r=r*x%M;x=x*x%M;}return r;}
int main(){for(long i=0;i<25600;i++)a[0][i]=(i*7919*(i*7919)+104729)%1000003;long d=1;for(int i=0;i<160;i++){d=d*a[i][i]%M;long v=inv(a[i][i]);for(int r=i+1;r<160;r++){long f=a[r][i]*v%M;for(int j=i;j<160;j++)a[r][j]=(a[r][j]-a[i][j]*f%M+M)%M;}}printf("%ld\n",d);}

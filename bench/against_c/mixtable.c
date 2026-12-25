#include <stdio.h>
#include <stdint.h>
typedef uint64_t U; static U t[4096], s;
static U mix(void){ s+=0x9E3779B97F4A7C15; U x=s; x=(x^x>>30)*0xBF58476D1CE4E5B9; return x^x>>27; }
int main(){ for(int i=0;i<4096;i++)t[i]=mix(); U sum=0; for(int k=0;k<2000;k++){ for(int i=0;i<4096;i++){ U y=t[(i+1)&4095]; t[i]^=y>>1|y<<63; } sum+=t[0]&1023; } printf("%llu\n",sum); }

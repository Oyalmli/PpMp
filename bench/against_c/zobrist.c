#include <stdio.h>
#include <stdint.h>
typedef uint64_t U; static U t[1024], s;
static U mix(void){ s+=0x9E3779B97F4A7C15; U x=s; x=(x^x>>30)*0xBF58476D1CE4E5B9; return x^x>>27; }
int main(){ for(int i=0;i<1024;i++)t[i]=mix(); U h=0,sum=0; for(int i=0;i<5000000;i++){ h^=t[h>>41&1023]; sum+=h&1023; } printf("%llu\n",sum); }

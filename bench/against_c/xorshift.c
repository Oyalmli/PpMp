#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef int64_t I; typedef uint64_t U;
static I seed=42; static inline I next(void){ seed=(seed*1103515245+12345)%2147483648; return seed/1000; }
int main(){U x=88172645463325252,h=0;for(int i=0;i<5000000;i++){x^=x<<13;x^=x>>7;x^=x<<17;h+=x&255;}printf("%llu\n",h);}

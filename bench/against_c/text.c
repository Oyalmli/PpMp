#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef int64_t I; static I A[4000000];
#define P(x) printf("%lld\n",(long long)(x))

int main(){I t=0;for(I i=0;i<200000;i++)for(const char*volatile s="The quick brown fox jumps over";*s;s++)t+=*s;P(t);}

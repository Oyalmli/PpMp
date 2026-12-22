#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef int64_t I; static I A[4000000];
#define P(x) printf("%lld\n",(long long)(x))

#define N (1<<20)
static I K[N],V[N];static I*f(I k){uint64_t h=(uint64_t)k*0x9e3779b97f4a7c15ull>>44;while(K[h]&&K[h]!=k)h=(h+1)&(N-1);K[h]=k;return V+h;}
static I go(I n){if(n==1)return 1;I*v=f(n);if(*v)return *v;return *v=go(n%2?n*3+1:n/2)+1;}
int main(){I m=0;for(I i=1;i<150000;i++){I l=go(i);if(l>m)m=l;}P(m);}

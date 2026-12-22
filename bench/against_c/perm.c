#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef int64_t I; static I A[4000000];
#define P(x) printf("%lld\n",(long long)(x))

static void go(I k){if(k==9){A[100]=((A[100]*31+A[0])*7+A[8])%1000003;return;}for(I i=k;i<9;i++){I a=A[k];A[k]=A[i];A[i]=a;go(k+1);a=A[k];A[k]=A[i];A[i]=a;}}
int main(){for(I i=0;i<9;i++)A[i]=i;go(0);P(A[100]);}

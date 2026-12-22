#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef int64_t I; static I A[4000000];
#define P(x) printf("%lld\n",(long long)(x))

static I n; static void go(I r){ if(r==9){n++;return;} for(I c=0;c<9;c++) if(!A[c]&&!A[20+r+c]&&!A[60+r-c]){A[c]=A[20+r+c]=A[60+r-c]=1;go(r+1);A[c]=A[20+r+c]=A[60+r-c]=0;}}
int main(){go(0);P(n);}

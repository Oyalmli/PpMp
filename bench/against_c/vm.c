#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef int64_t I; static I A[4000000];
#define P(x) printf("%lld\n",(long long)(x))

int main(){volatile I*M=A;I c[]={1,0,2,0,3,0,4,0,0,0};memcpy(A+100,c,sizeof c);A[0]=1000000;I pc=0;do{switch(A[pc*2+100]){case 1:A[1]+=A[0];pc++;break;case 2:A[2]^=A[1];pc++;break;case 3:A[0]--;pc++;break;case 4:pc=M[0]?0:pc+1;break;default:pc=-1;}}while(pc>=0);P(A[1]);P(A[2]);}

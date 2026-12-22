#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef int64_t I; static I A[4000000];
#define P(x) printf("%lld\n",(long long)(x))

#define S(x,y) {I t=A[x];A[x]=A[y];A[y]=t;}
static void go(I l,I h){if(l<h){I p=A[h],i=l;for(I j=l;j<h;j++)if(A[j]<p){S(i,j)i++;}S(i,h)go(l,i-1);go(i+1,h);}}
int main(){I s=42;for(I i=0;i<300000;i++){s=(s*1103515245+12345)%2147483648;A[i]=s/1000;}go(0,299999);I t=0;for(I i=0;i<300000;i++)t+=A[i]*(i%7);P(t);}

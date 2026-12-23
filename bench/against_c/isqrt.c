#include <stdio.h>
#include <stdint.h>
typedef int64_t I;
static I rt(I n){if(n<2)return n;I x=n/2+1;for(;;){I y=(n/x+x)/2;if(x>y)x=y;else return x;}}
int main(void){I s=0;for(I i=0;i<300000;i++)s+=rt(i*1234567);printf("%lld\n",(long long)s);}

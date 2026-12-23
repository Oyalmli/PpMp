#include <stdio.h>
#include <stdint.h>
static uint32_t S[16];
#define R(x,n) ((x)<<(n)|(x)>>(32-(n)))
#define Q(a,b,c,d) (S[a]+=S[b],S[d]=R(S[d]^S[a],16),S[c]+=S[d],S[b]=R(S[b]^S[c],12),S[a]+=S[b],S[d]=R(S[d]^S[a],8),S[c]+=S[d],S[b]=R(S[b]^S[c],7))
int main(void){for(uint32_t i=0;i<16;i++)S[i]=i*2654435761u;
for(int n=20000;n;n--)for(int k=0;k<10;k++){Q(0,4,8,12);Q(1,5,9,13);Q(2,6,10,14);Q(3,7,11,15);Q(0,5,10,15);Q(1,6,11,12);Q(2,7,8,13);Q(3,4,9,14);}
uint32_t x=0;for(int i=0;i<16;i++)x^=S[i];printf("%u\n",x);}

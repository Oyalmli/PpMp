#include <stdint.h>
#include <stdio.h>
#define TURN(x, n) ((x) << (n) | (x) >> (64 - (n)))
int main(){
  uint64_t a=0x736f6d6570736575,b=0x646f72616e646f6d,c=0x6c7967656e657261,d=0x7465646279746573;
  for(uint64_t i=0;i<3000000;i++){d^=i;for(int k=0;k<2;k++){
    a+=b;b=TURN(b,13)^a;a=TURN(a,32);c+=d;d=TURN(d,16)^c;
    a+=d;d=TURN(d,21)^a;c+=b;b=TURN(b,17)^c;c=TURN(c,32);}a^=i;}
  printf("%llu\n",(unsigned long long)(a^b^c^d));}

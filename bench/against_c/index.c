#include <stdint.h>
#include <stdio.h>
static uint8_t t[100000];
int main(){for(int i=100000,n=0;i;i--)t[n++]=(uint8_t)(i%26+97);long s=0;for(long i=0;i<300000;i++)s+=t[i*7919%100000];printf("%ld\n",s);}

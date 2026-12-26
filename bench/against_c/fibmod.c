#include <stdio.h>
int main(){long a=0,b=1;for(int i=0;i<20000000;i++){long c=(a+b)%1000000007;a=b;b=c;}printf("%ld\n",a);}

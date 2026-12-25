#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef int64_t I; typedef uint64_t U;
static I seed=42; static inline I next(void){ seed=(seed*1103515245+12345)%2147483648; return seed/1000; }
int main(){I a[10],c=0;for(int i=0;i<10;i++)a[i]=i;for(;;){c+=a[0]<a[9];I i=8;while(i>=0&&a[i]>a[i+1])i--;if(i<0)break;I j=9;while(a[i]>a[j])j--;I t=a[i];a[i]=a[j];a[j]=t;i++;j=9;while(i<j){t=a[i];a[i]=a[j];a[j]=t;i++;j--;}}printf("%lld\n",c);}

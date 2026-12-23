/* Public calibration only: exact empty or fixed fully touched 8 MiB. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
int main(int argc,char **argv) {
    if (argc!=2) return 2;
    if (strcmp(argv[1],"empty")==0) {
        return puts("control,empty,0")<0?1:0;
    }
    if (strcmp(argv[1],"touch8")!=0) return 2;
    const size_t n=8U*1024U*1024U;
    unsigned char *buf=malloc(n);
    if (!buf) return 1;
    volatile unsigned char *v=buf;
    for (size_t i=0;i<n;++i) v[i]=(unsigned char)((i/4096U+i)%251U);
    unsigned check=(unsigned)v[0] +(unsigned)v[n-1];
    if (check!=(unsigned)(((n-1)/4096U+n-1)%251U)) { free(buf);return 1; }
    free(buf);
    return puts("control,touch8,8388608")<0?1:0;
}

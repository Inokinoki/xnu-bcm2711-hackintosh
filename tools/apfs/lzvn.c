#include <string.h>
#include <stdint.h>
/* LZVN block without the end marker; stops when the output is full. Returns bytes written; *used = input consumed. */
long lzvn_dec(uint8_t *o,long n,const uint8_t *s,long sl,long *used){
 long i=0,p=0,D=0;
 while(p<n&&i<sl){
  uint8_t c=s[i];long L=0,Mx=0;
  if(c==0x06)break;
  if(c==0x0e||c==0x16){i++;continue;}
  if((c&0xf0)==0xe0){if(c==0xe0){L=s[i+1]+16;i+=2;}else{L=c&15;i++;}}
  else if((c&0xf0)==0xf0){if(c==0xf0){Mx=s[i+1]+16;i+=2;}else{Mx=c&15;i++;}}
  else if((c&0xe0)==0xa0){L=(c>>3)&3;Mx=((c&7)<<2|(s[i+1]&3))+3;D=s[i+1]>>2|s[i+2]<<6;i+=3;}
  else if((c&0xf0)==0x70||(c&0xf0)==0xd0||c==0x1e||c==0x26||c==0x2e||c==0x36||c==0x3e)return -1-i;
  else{L=c>>6;Mx=((c>>3)&7)+3;int k=c&7;
   if(k==6)i++;
   else if(k==7){D=s[i+1]|s[i+2]<<8;i+=3;}
   else{D=k<<8|s[i+1];i+=2;}}
  if(i+L>sl||p+L>n)return -1000000-i;
  memcpy(o+p,s+i,L);p+=L;i+=L;
  if(Mx){if(D<1||D>p)return -2000000-i;if(Mx>n-p)Mx=n-p;while(Mx--){o[p]=o[p-D];p++;}}
 }
 *used=i;return p;}

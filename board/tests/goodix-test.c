#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../components/MeizuGoodixTouch/MeizuGoodix.h"
static struct mg_touch touch;
static struct mg_event events[32];
static unsigned used;
static void event(void *context,const struct mg_event *e){(void)context;events[used++]=*e;}
static const uint8_t down[]={0x80,0,1,0,0,0,0x81,0,2,0,0x18,0x15,0xb4,0x2d,0x20,0,0x30,1};
static const uint8_t up[]={0x80,0,0,0,0,0,0x80,0};
static int spi(void *ctx,const uint8_t *tx,uint8_t *rx,unsigned n){
 (void)ctx;assert(tx[0]==0xf1 || tx[0]==0xf0);
 uint32_t address=(uint32_t)tx[1]<<24|(uint32_t)tx[2]<<16|(uint32_t)tx[3]<<8|tx[4];
 if(tx[0]==0xf0){assert(address==0x10280 && n==6 && tx[5]==0);return 0;}
 assert(tx[5]==255 && tx[6]==255 && tx[7]==255);memset(rx,0,n);
 uint8_t data[96]={0};
 if(address==0x10014){data[0]='G';data[1]='T';data[26]=155;}
 else if(address==0x10070){data[0]=96;data[81]=0x80;data[82]=2;data[83]=1;data[85]=8;data[87]=8;data[89]=0x38;data[90]=4;data[91]=0x24;data[92]=9;
 unsigned sum=0;for(unsigned i=0;i<94;i++)sum+=data[i];data[94]=sum&255;data[95]=sum>>8;}
 else if(address==0x10280){assert(n==98);memcpy(data,down,sizeof(down));}
 else if(address==0x10288){assert(n==18);memcpy(data,down+8,10);}
 else assert(0);
 memcpy(rx+8,data,n-8);return 0;
}
int main(void){
 touch.bus=(struct mg_bus){0,spi,event};assert(mg_probe(&touch)==0);assert(touch.report_address==0x10280);
 assert(mg_poll(&touch)==0 && used==1 && touch.active==1);
 assert(events[0].id==0 && events[0].down==1 && events[0].x==540 && events[0].y==1170);
 uint8_t corrupt[sizeof(down)];memcpy(corrupt,down,sizeof(down));corrupt[10]^=1;
 unsigned before=used;assert(mg_frame(&touch,corrupt,sizeof(corrupt))!=0 && touch.active==1 && used==before);
 assert(mg_frame(&touch,down,8)!=0 && touch.active==1 && used==before);
 assert(mg_frame(&touch,up,sizeof(up))==0 && !touch.active && used==2 && events[1].down==0);
 assert(events[1].x==540 && events[1].y==1170);
 touch.max_x=2160;touch.max_y=4680;
 assert(mg_frame(&touch,down,sizeof(down))==0 && events[2].x==270 && events[2].y==585);
 uint8_t outside[sizeof(down)];memcpy(outside,down,sizeof(down));outside[10]=0xff;outside[11]=0xff;
 unsigned sum=0;for(unsigned i=8;i<16;i++)sum+=outside[i];outside[16]=sum&255;outside[17]=sum>>8;
 before=used;assert(mg_frame(&touch,outside,sizeof(outside))==6 && used==before);
 assert(mg_poll(&touch)==0 && used>before); // Bad coordinates must not poison the next frame.
 assert(mg_read(&touch,0x10014,touch.info,MG_BUFFER+1)!=0);
 // Real phone coordinates formerly rejected: raw5882,12851 -> pixel588,1285.
 touch.max_x=1080;touch.max_y=2340;
 uint8_t pair[26]={0x80,0,2,0,0,0,0x82,0, 2,0,0xfa,0x16,0x33,0x32,0x26,0, 0x12,0,0x10,0x27,0x20,0x4e,0x20,0, 0,0};
 sum=0;for(unsigned i=8;i<24;i++)sum+=pair[i];pair[24]=sum&255;pair[25]=sum>>8;
 before=used;assert(mg_frame(&touch,pair,sizeof(pair))==0 && touch.active==3);
 assert(events[before].id==0 && events[before].x==588 && events[before].y==1285);
 assert(events[before+1].id==1 && events[before+1].x==1000 && events[before+1].y==2000);
 before=used;assert(mg_frame(&touch,up,sizeof(up))==0 && !touch.active && used==before+2);
 puts("PASS: atomic report read, sensor scaling, bad-coordinate recovery, SPI framing, version/IC-info discovery, contact coordinates, release, bad-frame isolation and read limits");
}

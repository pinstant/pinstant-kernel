/* Bounded, one-request-at-a-time subset of the Pinstant remote API.
 * Pair over physical USB only. Optional signed cartridge endpoint. */
#ifdef PIN_DASH_CARTS
#include "../../cart/shelf.h"
#define HTTP_LIMIT PCART_MAX
#else
#define HTTP_LIMIT 512
#endif
#include <stdlib.h>
#include "sha256.h"
#include "json.h"
extern unsigned remote_frames(void),remote_fps10(void);
extern int remote_in_dash(void);
static struct tcp_pcb *listener,*client;
static struct {
    char small[4096],*request;
    unsigned capacity,expected;
    unsigned used,remaining,offset,progress;
    byte reply[640*480*3+1024];
} http;
static unsigned remote_mask,release_at[21];
unsigned network_pad(void){
    if(remote_mask)for(int i=0;i<=20;i++)
        if((remote_mask&(1u<<i))&&(int)(sys_now()-release_at[i])>=0)remote_mask&=~(1u<<i);
    return remote_mask;
}
static int pad_command(const char *data,unsigned len){
    static const struct { const char *name;int bit; } buttons[]={
        {"up",0},{"down",1},{"left",2},{"right",3},{"a",4},{"b",5},
        {"x",6},{"start",7},{"lb",8},{"l1",8},{"rb",9},{"r1",9},{"y",10},{"select",20},{"back",20}
    };
    json_tok_t tokens[24];char name[16],action[12];int64_t hold=80;
    int count=json_parse(data,len,tokens,24);
    if(count<=0||tokens[0].type!=JSON_OBJ||
       json_get_str(data,tokens,count,0,"button",name,sizeof name)<0||
       json_get_str(data,tokens,count,0,"action",action,sizeof action)<0)return 0;
    json_get_int(data,tokens,count,0,"hold_ms",&hold);
    if(hold<1||hold>10000)hold=80;
    for(int i=0;i<sizeof buttons/sizeof *buttons;i++)if(!strcasecmp(name,buttons[i].name)){
        unsigned bit=buttons[i].bit;
        if(!strcmp(action,"up"))remote_mask&=~(1u<<bit);
        else if(!strcmp(action,"tap")||!strcmp(action,"down")){
            remote_mask|=1u<<bit;
            release_at[bit]=sys_now()+(!strcmp(action,"down")?30000:(unsigned)hold);
        }else return 0;
        return 1;
    }
    return 0;
}
static int valid_bearer(const char *p,unsigned len){
    if(len!=71||memcmp(p,"Bearer ",7))return 0;
    byte digest[32];sha256(p+7,64,digest);
    volatile unsigned diff=0;
    for(unsigned i=0;i<32;i++)diff|=digest[i]^station_cfg.token_hash[i];
    wc_wipe(digest,sizeof digest);return !diff;
}
static void respond(unsigned status,const char *type,unsigned n){
    char header[220];
    int h=snprintf(header,sizeof header,"HTTP/1.1 %u %s\r\nContent-Type: %s\r\nContent-Length: %u\r\nConnection: close\r\nCache-Control: no-store\r\n\r\n",
        status,status==200?"OK":"Error",type,n);
    http.offset=256-h;http.remaining=h+n;
    memcpy(http.reply+http.offset,header,h);
}
static void capture(unsigned scale){
    byte *out=http.reply+256;
    unsigned n=snprintf((char*)out,32,"P6\n%u %u\n255\n",640/scale,480/scale);
    const unsigned short *pixels=(const unsigned short*)PS101_FB;
    for(unsigned y=0;y<480;y+=scale)for(unsigned x=0;x<640;x+=scale){
        unsigned v=pixels[640*y+x];
        out[n++]=(v>>11)*255/31;out[n++]=((v>>5)&63)*255/63;out[n++]=(v&31)*255/31;
    }
    respond(200,"image/x-portable-pixmap",n);
}
static void route(char *path,int auth,const char *body,unsigned size){
    char *out=(char*)http.reply+256;
    unsigned status=200;
    if(!strcmp(path,"GET /v1/hello")){
        byte *m=station_cfg.mac;
        snprintf(out,600,"{\"service\":\"pinstant-remote\",\"api\":1,\"console\":\"%02x%02x%02x%02x%02x%02x\",\"model\":\"PS101\",\"pairing\":\"usb\"}",
            m[0],m[1],m[2],m[3],m[4],m[5]);
    }else if(!auth){
        status=401;strcpy(out,"{\"error\":\"USB pairing required\"}");
#ifdef PIN_DASH_CARTS
    }else if(!strcmp(path,"POST /v1/carts")){
        const char *result=remote_in_dash()?shelf_command(body,size):"BUSY";
        snprintf(out,100,"{\"result\":\"%s\"}",result);
    }else if(shelf_active()&&(!strcmp(path,"GET /v1/status")||!strcmp(path,"GET /v1/perf"))){
        snprintf(out,300,"{\"model\":\"PS101\",\"program\":{\"front\":{\"id\":\"%s\",\"kind\":\"game\"},\"behind\":[]},\"frames\":%u}",shelf_active(),shelf_frames());
#endif
    }else if(!strcmp(path,"GET /v1/status")||!strcmp(path,"GET /v1/perf")){
        unsigned fps=remote_fps10();
        snprintf(out,600,"{\"model\":\"PS101\",\"ip\":\"%s\",\"program\":{\"front\":{\"id\":\"%s\",\"kind\":\"%s\"},\"behind\":[]},\"frames\":%u,\"fps\":%u.%u,\"net\":{\"rx\":%u,\"tx\":%u,\"channel\":%u}}",
            ip4addr_ntoa(netif_ip4_addr(&wlan)),remote_in_dash()?"pinstant.home":"glquake",
            remote_in_dash()?"shell":"game",remote_frames(),fps/10,fps%10,rx_count,tx_count,sta.ch);
    }else if(!strcmp(path,"GET /v1/screenshot?list=1")){
        strcpy(out,"{\"planes\":[{\"plane\":0,\"overlay\":-1,\"src\":[640,480],\"pos\":[0,0],\"size\":[640,480],\"alpha\":4095}]}");
    }else if(!strncmp(path,"GET /v1/screenshot?scale=",25)&&strchr("124",path[25])&&path[25]&&
             (!path[26]||!strcmp(path+26,"&plane=0"))){
        capture(path[25]-'0');return;
    }else if(!strcmp(path,"POST /v1/input/release")){
        remote_mask=0;strcpy(out,"{\"ok\":true}");
    }else if(!strcmp(path,"POST /v1/input/pad")){
        if(!pad_command(body,size)){status=400;strcpy(out,"{\"error\":\"Unsupported button\"}");}
        else strcpy(out,"{\"ok\":true}");
    }else{status=404;strcpy(out,"{\"error\":\"Unsupported PS101 operation\"}");}
    respond(status,"application/json",strlen(out));
}
static void release_request(void){
    if(http.request){
        wc_wipe(http.request,http.used);
        if(http.request!=http.small)free(http.request);
    }
    http.request=NULL;http.used=http.expected=http.capacity=0;
}
static int parse_request(void){
    if(http.expected&&http.used<http.expected)return 0;
    char *req=http.request,*end=strstr(req,"\r\n\r\n");
    if(!end)return http.used>=1536?-1:0;
    if(end+4-req>1536)return -1;
    char *first=strstr(req,"\r\n");
    if(first-req<10||memcmp(first-9," HTTP/1.",8))return -1;
    int auth=0,has_len=0;
    unsigned size=0;
    for(char *h=first+2;h<end;){
        char *e=strstr(h,"\r\n");
        if(!e||e>end)return -1;
        if(!strncasecmp(h,"Authorization: ",15))auth=valid_bearer(h+15,e-h-15);
        if(!strncasecmp(h,"Transfer-Encoding:",18))return -1;
        if(!strncasecmp(h,"Content-Length: ",16)){
            if(has_len++)return -1;
            for(char *p=h+16;p<e;p++){
                if(*p<'0'||*p>'9')return -1;
                size=10*size+*p-'0';if(size>HTTP_LIMIT)return -1;
            }
        }
        h=e+2;
    }
    unsigned total=(unsigned)(end+4-req)+size;
    if(http.used>total)return -1;
    if(http.used<total){
        if(total>=http.capacity){
            if(!auth||first-9-req!=14||memcmp(req,"POST /v1/carts",14))return -1;
            char *next=malloc(total+1);
            if(!next)return -1;
            memcpy(next,req,http.used+1);
            wc_wipe(req,http.used);
            http.request=next;http.capacity=total+1;
        }
        http.expected=total;
        return 0;
    }
    first[-9]=0;
    if(size>512&&strcmp(req,"POST /v1/carts"))return -1;
    route(req,auth,end+4,size);release_request();
    return 1;
}
static void detach_client(void){
    tcp_recv(client,0);tcp_err(client,0);
    client=0;release_request();
}
static void abort_client(void){
    struct tcp_pcb *pcb=client;detach_client();tcp_abort(pcb);
}
static void dev_poll(void){
    if(!client)return;
    if(sys_now()-http.progress>6000){abort_client();return;}
    if(!http.remaining)return;
    for(int i=0;i<4&&http.remaining;i++){
        unsigned n=http.remaining<2920?http.remaining:2920;
        if(tcp_sndbuf(client)<n||tcp_write(client,http.reply+http.offset,n,TCP_WRITE_FLAG_COPY)!=ERR_OK)break;
        http.offset+=n;http.remaining-=n;http.progress=sys_now();
    }
    tcp_output(client);
    if(!http.remaining){
        struct tcp_pcb *pcb=client;detach_client();
        if(tcp_close(pcb)!=ERR_OK)tcp_abort(pcb);
    }
}
static void dev_error(void *arg,err_t error){
    client=0;release_request();
}
static err_t dev_recv(void *arg,struct tcp_pcb *pcb,struct pbuf *p,err_t err){
    if(!p){
        if(!http.remaining){abort_client();return ERR_ABRT;}
        return ERR_OK;
    }
    unsigned n=p->tot_len;
    int ok=1;
    for(unsigned offset=0;offset<n;){
        if(http.remaining||!http.request){ok=0;break;}
        unsigned take=http.capacity-http.used-1;
        if(take>n-offset)take=n-offset;
        if(!take||pbuf_copy_partial(p,http.request+http.used,take,offset)!=take){ok=0;break;}
        http.used+=take;offset+=take;http.request[http.used]=0;
        http.progress=sys_now();
        if(parse_request()<0){ok=0;break;}
    }
    tcp_recved(pcb,n);pbuf_free(p);
    if(!ok){abort_client();return ERR_ABRT;}
    return ERR_OK;
}
static err_t dev_accept(void *arg,struct tcp_pcb *pcb,err_t err){
    if(!pcb)return ERR_MEM;
    if(client||!ip4_addr_netcmp(&pcb->remote_ip,netif_ip4_addr(&wlan),netif_ip4_netmask(&wlan))){
        tcp_abort(pcb);return ERR_ABRT;
    }
    http.request=http.small;http.capacity=sizeof http.small;http.expected=0;
    client=pcb;http.used=http.remaining=0;http.progress=sys_now();
    tcp_recv(pcb,dev_recv);tcp_err(pcb,dev_error);
    return ERR_OK;
}
static void dev_stop(void){
    if(client)abort_client();
    if(listener){tcp_close(listener);listener=0;}
    remote_mask=0;
}
static void dev_start(void){
    dev_stop();
    unsigned paired=0;
    for(unsigned i=0;i<32;i++)paired|=station_cfg.token_hash[i];
    if(!paired)return;
    struct tcp_pcb *pcb=tcp_new();
    if(!pcb)return;
    if(tcp_bind(pcb,IP_ADDR_ANY,7800)!=ERR_OK||!(listener=tcp_listen(pcb))){
        tcp_close(pcb);debug_line("DEV BIND FAILED");return;
    }
    tcp_accept(listener,dev_accept);debug_line("PINCTL READY");
}

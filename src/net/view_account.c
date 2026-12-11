// GPL-2.0-or-later. No networking or shared mutable state in this module.
#include "view_account.h"
#include "../lib/sha256.h"
#include "../lib/json.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

void view_account_wipe(void *p, size_t n) { volatile unsigned char *v=p; while(n--) *v++=0; }
static int hex64(const char *s) {
    if (!s || strlen(s)!=64) return 0;
    for(int i=0;i<64;i++) if(!((s[i]>='0'&&s[i]<='9')||(s[i]>='a'&&s[i]<='f'))) return 0;
    return 1;
}
static int equal64(const char *a,const char *b) {
    unsigned d=0;for(int i=0;i<64;i++)d|=(unsigned char)a[i]^(unsigned char)b[i];return !d;
}
static void mac(const char key[65],const char *msg,char out[65]) {
    unsigned char pad[64],inner[32],digest[32];sha256_ctx c;
    for(int i=0;i<64;i++)pad[i]=(unsigned char)key[i]^0x36;
    sha256_init(&c);sha256_update(&c,pad,64);sha256_update(&c,msg,strlen(msg));sha256_final(&c,inner);
    for(int i=0;i<64;i++)pad[i]=(unsigned char)key[i]^0x5c;
    sha256_init(&c);sha256_update(&c,pad,64);sha256_update(&c,inner,32);sha256_final(&c,digest);
    sha256_hex(digest,out);view_account_wipe(&c,sizeof c);view_account_wipe(pad,sizeof pad);
    view_account_wipe(inner,sizeof inner);view_account_wipe(digest,sizeof digest);
}
void view_account_device(const char key[65],char out[65]) {mac(key,"pinstant-view-device-v1",out);}

int view_account_key_json(const char *js,size_t len,char key[65]) {
    key[0]=0;
    if(!js||!len||len>256u*1024u)return -1;
    json_tok_t *t=malloc(2048*sizeof *t);if(!t)return -1;
    int nt=json_parse(js,len,t,2048),found=0;
    if(nt>0&&t[0].type==JSON_ARR)for(int i=0;i<t[0].size;i++) {
        int o=json_arr_get(t,nt,0,i),en,b=1;
        char url[192],token[256],candidate[65];unsigned char digest[32];
        if(o<0||t[o].type!=JSON_OBJ)continue;
        int u=json_obj_get(js,t,nt,o,"url");
        if(u<0||t[u].type!=JSON_STR)continue;
        int url_len=json_str(js,&t[u],url,sizeof url);
        if(url_len<0||url_len!=(int)strlen(url))continue;
        if(strcmp(url,"https://pinstant.ezmuze.co.uk")&&strcmp(url,"https://pinstant.ezmuze.co.uk/"))continue;
        en=json_obj_get(js,t,nt,o,"enabled");if(en>=0&&(json_bool(js,&t[en],&b)||!b))continue;
        int a=json_obj_get(js,t,nt,o,"account");
        int v=a>=0?json_obj_get(js,t,nt,a,"token"):-1;
        if(v<0||t[v].type!=JSON_STR||t[v].end-t[v].start>=(int)sizeof token)continue;
        int token_len=json_str(js,&t[v],token,sizeof token);
        if(token_len<=0||token_len!=(int)strlen(token)){view_account_wipe(token,sizeof token);continue;}
        int valid=1;for(const char *p=token;*p;p++)if((unsigned char)*p<33||(unsigned char)*p>126)valid=0;
        if(!valid){view_account_wipe(token,sizeof token);continue;}
        sha256(token,strlen(token),digest);sha256_hex(digest,candidate);
        view_account_wipe(token,sizeof token);view_account_wipe(digest,sizeof digest);
        if(found&&!equal64(key,candidate)){found=-1;view_account_wipe(candidate,sizeof candidate);break;}
        memcpy(key,candidate,65);found=1;view_account_wipe(candidate,sizeof candidate);
    }
    free(t);if(found!=1){view_account_wipe(key,65);return -1;}return 0;
}

int view_account_origin(const char *s) {
    // The store performs full IP validation. Locally accept canonical private
    // IPv4 origins only; no hostnames, credentials, ports or paths supplied by a caller.
    unsigned octets[4];
    if(!s||strncmp(s,"http://",7))return 0;
    const char *p=s+7;
    for(int i=0;i<4;i++) {
        const char *start=p;unsigned v=0;
        if(*p<'0'||*p>'9')return 0;
        while(*p>='0'&&*p<='9') {v=v*10+(unsigned)(*p++-'0');if(v>255||p-start>3)return 0;}
        if(p-start>1&&*start=='0')return 0;
        octets[i]=v;if(i<3&&*p++!='.')return 0;
    }
    if(strcmp(p,":7800"))return 0;
    unsigned a=octets[0],b=octets[1];
    return a==10||a==127||(a==192&&b==168)||(a==172&&b>=16&&b<=31)||(a==169&&b==254);
}
int view_account_begin(struct view_account_challenge *c,const char key[65],const char *nonce,const char *origin,uint32_t now) {
    if(!c||!hex64(key)||!hex64(nonce)||!view_account_origin(origin))return -1;
    memset(c,0,sizeof *c);memcpy(c->nonce,nonce,65);view_account_device(key,c->device);
    snprintf(c->origin,sizeof c->origin,"%s",origin);c->until=now+VIEW_ACCOUNT_CHALLENGE_MS;c->used=1;return 0;
}
int view_account_consume(struct view_account_challenge *c,const char key[65],const char *nonce,const char *origin,const char *signature,uint32_t now) {
    if(!c||!c->used||!hex64(key)||!hex64(nonce)||!hex64(signature)||!origin)return -1;
    if((int32_t)(c->until-now)<=0||++c->attempts>5){c->used=0;return -1;}
    char device[65],expected[65],msg[320];view_account_device(key,device);
    int same=equal64(device,c->device)&&equal64(nonce,c->nonce)&&!strcmp(origin,c->origin);
    snprintf(msg,sizeof msg,"pinstant-view-grant-v1\n%s\n%s\n%s\nview",c->device,c->nonce,c->origin);
    mac(key,msg,expected);same&=equal64(expected,signature);
    view_account_wipe(device,sizeof device);view_account_wipe(expected,sizeof expected);view_account_wipe(msg,sizeof msg);
    if(!same)return -1;
    c->used=0;
    return 0;
}

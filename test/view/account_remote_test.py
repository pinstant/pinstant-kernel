"""Compile actual HTTP grant handlers and token checks against a host transport."""
from pathlib import Path
import hashlib, hmac, json, subprocess

root = Path(__file__).resolve().parents[2]
source = (root / "src/net/remote.c").read_text()
key = hashlib.sha256(b"test_device_account").hexdigest()
nonce = "42" * 32
origin = "http://192.168.0.10:7800"
device = hmac.new(key.encode(), b"pinstant-view-device-v1", hashlib.sha256).hexdigest()
sig = hmac.new(key.encode(), f"pinstant-view-grant-v1\n{device}\n{nonce}\n{origin}\nview".encode(), hashlib.sha256).hexdigest()
begin = json.dumps({"origin": origin})
finish = json.dumps({"origin": origin, "nonce": nonce, "signature": sig})
code = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "view_account.h"
#include "../lib/json.h"
#include "../lib/sha256.h"
struct rconn { char jbody[512]; int jlen; uint32_t account_view_until; };
static uint32_t tm=1000;
static int status; static char response[1024];
static uint32_t now_ms(void){return tm;}
static void reply(struct rconn*c,int s,const char*t,const char*b){(void)c;(void)t;status=s;snprintf(response,sizeof response,"%s",b);}
static void reply_err(struct rconn*c,int s,const char*b){reply(c,s,"",b);}
static void random_bytes(uint8_t*b,int n){memset(b,0x42,n);}
static int unhex(const char*s,uint8_t*b,int n){for(int i=0;i<n;i++){unsigned v;if(sscanf(s+i*2,"%2x",&v)!=1)return -1;b[i]=(uint8_t)v;}return 0;}
static void hexs(const uint8_t*b,int n,char*out){for(int i=0;i<n;i++)sprintf(out+i*2,"%02x",b[i]);}
static void dbg_log(const char*s){(void)s;}
'''
code += source[source.index("#define VCODE_MS"):source.index("// Storage reads stay on the foreground")]
code += source[source.index("static void h_account_ready("):source.index("static void h_view_account(")]
code += r'''
static void body(struct rconn*c,const char*s){snprintf(c->jbody,sizeof c->jbody,"%s",s);c->jlen=(int)strlen(c->jbody);}
int main(void){
 struct rconn c={0}; const char *key=KEY;
 body(&c,BEGIN);h_account_ready(&c,0,"");assert(status==409);
 h_account_ready(&c,0,key);assert(status==200&&strstr(response,DEVICE));
 h_account_ready(&c,0,key);assert(status==429);
 body(&c,FINISH);h_account_ready(&c,1,key);assert(status==200&&strstr(response,"\"scope\":\"view\"")&&strstr(response,"\"expires_s\":900"));
 json_tok_t tokens[20];char token[65];int n=json_parse(response,strlen(response),tokens,20);
 assert(!json_get_str(response,tokens,n,0,"token",token,sizeof token));
 assert(vtok_check(&c,token)&&c.account_view_until==tm+VIEW_ACCOUNT_SESSION_MS);
 tm+=VIEW_ACCOUNT_SESSION_MS;assert(!vtok_check(&c,token));
 h_account_ready(&c,1,key);assert(status==403); // consumed even after session expires
 body(&c,BEGIN);h_account_ready(&c,0,key);assert(status==200);
 body(&c,FINISH);tm+=VIEW_ACCOUNT_CHALLENGE_MS;h_account_ready(&c,1,key);assert(status==403);
 body(&c,"{\"origin\":\"http://8.8.8.8:7800\"}");h_account_ready(&c,0,key);assert(status==400);
 puts("PASS production account HTTP: linked account required, start rate, signed exchange, replay/expiry, viewer scope and token expiry");
}
'''
for marker, value in {"KEY":key,"BEGIN":begin,"FINISH":finish,"DEVICE":device}.items():
    code = code.replace(marker, json.dumps(value))
out = root / "build/view-account-tests"
out.mkdir(parents=True, exist_ok=True)
(out / "remote.c").write_text(code)
exe = out / "remote.exe"
subprocess.run(["clang", "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                "-D_CRT_SECURE_NO_WARNINGS", "-Isrc/net", str(out / "remote.c"),
                "src/net/view_account.c", "src/lib/json.c", "src/lib/sha256.c", "-o", str(exe)], cwd=root, check=True)
subprocess.run([str(exe)], check=True)

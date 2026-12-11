"""Production C verifier against Python HMAC: replay, account, origin and expiry."""
from pathlib import Path
import hashlib, hmac, json, subprocess

ROOT = Path(__file__).resolve().parents[2]
out = ROOT / "build/view-account-tests"
out.mkdir(parents=True, exist_ok=True)
token = "pst_public_test_token"
key = hashlib.sha256(token.encode()).hexdigest()
device = hmac.new(key.encode(), b"pinstant-view-device-v1", hashlib.sha256).hexdigest()
nonce = "34" * 32
origin = "http://192.168.0.10:7800"
sig = hmac.new(key.encode(), f"pinstant-view-grant-v1\n{device}\n{nonce}\n{origin}\nview".encode(), hashlib.sha256).hexdigest()
source = r'''
#include <assert.h>
#include <string.h>
#include <stdio.h>
#include "view_account.h"
int main(void) {
 const char *key=KEY,*nonce=NONCE,*origin=ORIGIN,*signature=SIGNATURE;
 char device[65],got[65]; struct view_account_challenge c;
 view_account_device(key,device); assert(!strcmp(device,DEVICE));
 assert(view_account_origin(origin));
 assert(!view_account_origin("http://192.168.0.10:7800/"));
 assert(!view_account_origin("http://192.168.0.10:7800@evil"));
 assert(!view_account_origin("http://192.168.000.10:7800"));
 assert(!view_account_origin("http://8.8.8.8:7800"));
 assert(!view_account_begin(&c,key,nonce,origin,100));
 assert(!view_account_consume(&c,key,nonce,origin,signature,101));
 assert(view_account_consume(&c,key,nonce,origin,signature,102)<0);
 assert(!view_account_begin(&c,key,nonce,origin,100));
 assert(view_account_consume(&c,key,nonce,"http://192.168.0.11:7800",signature,101)<0);
 assert(view_account_consume(&c,key,nonce,origin,signature,90100)<0);
 assert(!view_account_begin(&c,key,nonce,origin,0xfffffff0u));
 assert(!view_account_consume(&c,key,nonce,origin,signature,12));
 assert(!view_account_begin(&c,key,nonce,origin,100));
 char wrong[65];memset(wrong,'0',64);wrong[64]=0;
 assert(view_account_consume(&c,wrong,nonce,origin,signature,101)<0);
 assert(view_account_consume(&c,key,wrong,origin,signature,101)<0);
 assert(view_account_consume(&c,key,nonce,origin,wrong,101)<0);
 const char *js=STORES;
 assert(!view_account_key_json(js,strlen(js),got));assert(!strcmp(got,key));
 const char *disabled="[{\"url\":\"https://pinstant.ezmuze.co.uk\",\"enabled\":false,\"account\":{\"token\":\"x\"}}]";
 assert(view_account_key_json(disabled,strlen(disabled),got)<0&&!got[0]);
 const char *evil="[{\"url\":\"https://pinstant.ezmuze.co.uk.evil\",\"account\":{\"token\":\"x\"}}]";
 assert(view_account_key_json(evil,strlen(evil),got)<0);
 assert(view_account_key_json("[broken",7,got)<0);
 puts("Account viewer verifier: matching HMAC, pairing, origin, replay, expiry/wrap and store selection passed");
}
'''
for name, value in {"KEY": key, "NONCE": nonce, "ORIGIN": origin, "SIGNATURE": sig, "DEVICE": device,
                    "STORES": json.dumps([{"url": "https://pinstant.ezmuze.co.uk", "enabled": True, "account": {"token": token}}])}.items():
    source = source.replace(name, json.dumps(value))
(out / "test.c").write_text(source)
exe = out / "test.exe"
subprocess.run(["clang", "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-misleading-indentation",
                "-Isrc/net", str(out / "test.c"), "src/net/view_account.c", "src/lib/json.c", "src/lib/sha256.c", "-o", str(exe)], cwd=ROOT, check=True)
subprocess.run([str(exe)], check=True)

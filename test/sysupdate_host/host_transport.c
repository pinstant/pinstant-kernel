// Host platform providers for the production ktls.c transport.
// SPDX-License-Identifier: GPL-2.0-or-later
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include "../../src/net/nsock.h"
#include "../../src/net/ktls.h"
uint64_t ktls_plat_now_us(void){
    struct timespec ts;clock_gettime(CLOCK_MONOTONIC,&ts);
    return (uint64_t)ts.tv_sec*1000000+ts.tv_nsec/1000;
}
int ktls_plat_time(int64_t *seconds){*seconds=(int64_t)time(0);return 2;}
int ktls_plat_random(void *data,size_t size){
    FILE *f=fopen("/dev/urandom","rb");if(!f)return -1;
    size_t got=fread(data,1,size,f);fclose(f);return got==size?0:-1;
}
void *ktls_plat_read_bundle(size_t *size){
    // Public system trust roots only. No credential/configuration files.
    FILE *f=fopen("/etc/ssl/certs/ca-certificates.crt","rb");if(!f)return 0;
    if(fseek(f,0,SEEK_END)){fclose(f);return 0;}
    long length=ftell(f);if(length<=0||length>4*1024*1024){fclose(f);return 0;}
    rewind(f);char *data=malloc((size_t)length+1);if(!data){fclose(f);return 0;}
    size_t got=fread(data,1,(size_t)length,f);fclose(f);
    if(got!=(size_t)length){free(data);return 0;}data[got]=0;*size=got;return data;
}
// ---------------------------------------------- nsock over POSIX sockets --
static struct { int used, fd, connected; } sk[NSOCK_MAX];
static int open_socks;

int nsock_tcp_connect(uint32_t ip_be, uint16_t port)
{
    int i = 0;
    while (i < NSOCK_MAX && sk[i].used) i++;
    if (i == NSOCK_MAX) return NSOCK_E_NOMEM;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    fcntl(fd, F_SETFL, O_NONBLOCK);
    struct sockaddr_in a = { 0 };
    a.sin_family = AF_INET; a.sin_port = htons(port); a.sin_addr.s_addr = ip_be;
    if (connect(fd, (struct sockaddr *)&a, sizeof a) < 0 && errno != EINPROGRESS) { close(fd); return NSOCK_E_REFUSED; }
    sk[i].used = 1; sk[i].fd = fd; sk[i].connected = 0;
    open_socks++;
    return i;
}
int nsock_state(int h)
{
    if (h < 0 || h >= NSOCK_MAX || !sk[h].used) return NSOCK_E_BADF;
    if (!sk[h].connected) {
        struct pollfd p = { sk[h].fd, POLLOUT, 0 };
        if (poll(&p, 1, 0) <= 0) return NSOCK_S_CONNECTING;
        int e = 0; socklen_t l = sizeof e;
        getsockopt(sk[h].fd, SOL_SOCKET, SO_ERROR, &e, &l);
        if (e) return NSOCK_E_REFUSED;
        sk[h].connected = 1;
    }
    return NSOCK_S_OPEN;
}
long nsock_send(int h, const void *p, size_t n)
{
    long k = send(sk[h].fd, p, n, MSG_NOSIGNAL);
    if (k < 0) return errno == EAGAIN || errno == EWOULDBLOCK ? 0 : NSOCK_E_RESET;
    return k;
}
long nsock_recv(int h, void *p, size_t n)
{
    long k = recv(sk[h].fd, p, n, 0);
    if (k == 0) return NSOCK_E_EOF;
    if (k < 0) return errno == EAGAIN || errno == EWOULDBLOCK ? 0 : NSOCK_E_RESET;
    return k;
}
static int sclose(int h)
{
    if (h < 0 || h >= NSOCK_MAX || !sk[h].used) return NSOCK_E_BADF;
    close(sk[h].fd);
    sk[h].used = 0;
    open_socks--;
    return 0;
}
int nsock_close(int h) { return sclose(h); }
int nsock_abort(int h) { return sclose(h); }
static struct { int used; uint32_t ip; int ok; } rs[8];
int nsock_resolve_start(const char *name)
{
    int i = 0;
    while (i < 8 && rs[i].used) i++;
    if (i == 8) return NSOCK_E_NOMEM;
    struct addrinfo hint = { 0 }, *res = 0;
    hint.ai_family = AF_INET;
    rs[i].used = 1;
    rs[i].ok = getaddrinfo(name, 0, &hint, &res) == 0 && res;
    if (rs[i].ok) rs[i].ip = ((struct sockaddr_in *)res->ai_addr)->sin_addr.s_addr;
    if (res) freeaddrinfo(res);
    return i;
}
int nsock_resolve_result(int h, uint32_t *ip)
{
    rs[h].used = 0;
    if (!rs[h].ok) return NSOCK_E_NOTFOUND;
    *ip = rs[h].ip;
    return 1;
}
void nsock_resolve_cancel(int h) { rs[h].used = 0; }


static int probe_done,probe_error,probe_terr,probe_status;
static void probe_finish(http_req *r,int error){probe_done=1;probe_error=error;probe_terr=r->terr;probe_status=r->status;}
int sysupdate_transport_probe(const char *url,int reject){
    http_set_transport(ktls_transport());http_req request;
    http_req_init(&request,"GET",url);request.on_done=probe_finish;
    request.timeout_ms=5000;request.max_retries=-1;
    if(http_request(&request)!=HTTP_OK)return 1;
    uint64_t start=ktls_plat_now_us();
    while(!probe_done&&ktls_plat_now_us()-start<10000000){http_poll();usleep(100);}
    if(!probe_done){http_cancel(&request);fprintf(stderr,"transport probe timed out\n");return 1;}
    int ok=reject?(probe_error==HTTP_ERR_TLS&&probe_terr==KTLS_F_UNTRUSTED):(probe_error==HTTP_OK&&probe_status==200);
    printf("verified transport %s: err%d terr%d HTTP%d %s\n",reject?"reject":"GET",probe_error,probe_terr,probe_status,ok?"PASS":"FAIL");
    return !ok;
}

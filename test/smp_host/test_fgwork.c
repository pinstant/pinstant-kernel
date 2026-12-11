// Cancellation, queue ownership and detached payload lifetime. GPL-2.0-or-later.
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <pthread.h>
#include "spin.h"
#include "smpcall.h"
#include "fgwork.h"
static volatile int stop, entered, finish;
static uint32_t ran, cancelled;
static void count(struct fgwork *w, void *arg) { (void)w; ran += *(int *)arg; }
static void slow(struct fgwork *w, void *arg)
{
    (void)w; (void)arg;
    __atomic_store_n(&entered, 1, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&finish, __ATOMIC_ACQUIRE)) { }
}
static void *consumer(void *arg)
{
    (void)arg; spin_host_core = 1;
    while (!__atomic_load_n(&stop, __ATOMIC_ACQUIRE)) smp_drain(&fg_calls, 32);
    smp_drain(&fg_calls, 32); return NULL;
}
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#x); return 1; } } while(0)
int main(void)
{
    spin_host_core = 0; spin_go_live();
    struct fgwork w; int one = 1;
    CHECK(fgwork_post(&w,count,&one)==0);
    CHECK(fgwork_cancel(&w)==1);
    CHECK(!fgwork_done(&w)); // cancelled is not released: the ring still has its pointer
    spin_host_core=1; CHECK(smp_drain(&fg_calls,1)==1);
    CHECK(fgwork_done(&w) && ran==0); spin_host_core=0;
    CHECK(fgwork_post(&w,slow,NULL)==0);
    pthread_t t; CHECK(!pthread_create(&t,NULL,consumer,NULL));
    while (!__atomic_load_n(&entered,__ATOMIC_ACQUIRE)) { }
    CHECK(!fgwork_cancel(&w)); CHECK(!fgwork_done(&w));
    __atomic_store_n(&finish,1,__ATOMIC_RELEASE);
    while (!fgwork_done(&w)) { }
    for (int i=0;i<100000;i++) {
        struct fgwork *job=malloc(sizeof *job); int *payload=malloc(sizeof *payload); *payload=1;
        while (fgwork_post(job,count,payload)<0) { }
        if ((i&1) && fgwork_cancel(job)) cancelled++;
        while (!fgwork_done(job)) { }
        free(payload); free(job); // ASan verifies the consumer has no remaining access
    }
    __atomic_store_n(&stop,1,__ATOMIC_RELEASE); pthread_join(t,NULL);
    CHECK(ran+cancelled==100000); CHECK(!spin_violations);
    printf("fgwork: 100000 completion/cancel races, running detach and payload lifetime pass\n"); return 0;
}

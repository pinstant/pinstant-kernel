/* SPDX-License-Identifier: MIT. Owner-scoped OS loading jobs, separate from ABI 1. */
#ifndef PIN_LOADING_JOB_H
#define PIN_LOADING_JOB_H
#include <stdint.h>
#define PIN_LOADING_ABI UINT32_C(0x4c4a4231)
#define PIN_LOADING_CANCELABLE 1u
#define PIN_LOADING_RUNNING 1u
#define PIN_LOADING_DONE 2u
#define PIN_LOADING_FAILED 3u
#define PIN_LOADING_CANCELED 4u
#define PIN_LOADING_CANCELLED (-1000)
struct pin_loading_desc {uint32_t size,flags;char title[48],stage[48];};
struct pin_loading_update {uint32_t size;int32_t progress;char stage[48];};
struct pin_loading_status {
    uint32_t size,state,flags,cancel_requested;
    int32_t progress,result;
    uint64_t revision;
    char title[48],stage[48];
};
struct pin_loading_api {
    uint32_t abi_major,abi_minor,size,reserved;
    /* Main only. One running job per foreground worker session. Strings inline. */
    int (*begin)(const struct pin_loading_desc *,uint64_t *);
    int (*attach)(uint64_t job,uint64_t worker);
    /* Worker safe; progress is -1 indeterminate or 0..1000 measured units. */
    int (*update)(uint64_t,const struct pin_loading_update *);
    int (*status)(uint64_t,struct pin_loading_status *);
    int (*cancel)(uint64_t);
    /* Main only, after the attached worker retires. Terminal state remains
     * queryable until the next begin. Handles never survive owner teardown. */
    int (*finish)(uint64_t,int result);
};
#endif

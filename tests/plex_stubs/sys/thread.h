#pragma once
#include <stdint.h>
typedef uint64_t sys_ppu_thread_t;
typedef int32_t s32; typedef uint64_t u64;
#define THREAD_JOINABLE 1
int sysThreadCreate(sys_ppu_thread_t *,void (*)(void *),void *,int,int,int,char *);
int sysThreadJoin(sys_ppu_thread_t,u64 *);

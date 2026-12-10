#pragma once
#include <sys/thread.h>
#define SYS_O_RDONLY 0
#define SYS_O_WRONLY 1
#define SYS_O_CREAT 2
#define SYS_O_TRUNC 4
#define SYS_O_EXCL 8
int sysLv2FsOpen(const char *,int,s32 *,int,void *,int);
int sysLv2FsRead(s32,void *,u64,u64 *);
int sysLv2FsWrite(s32,const void *,u64,u64 *);
int sysLv2FsClose(s32);
int sysLv2FsMkdir(const char *,unsigned);
int sysLv2FsRename(const char *,const char *);
int sysLv2FsUnlink(const char *);
int sysLv2FsFsync(s32);

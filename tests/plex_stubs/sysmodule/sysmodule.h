#pragma once
enum { SYSMODULE_NET, SYSMODULE_FS };
#define SYSMODULE_LOADED 0
int sysModuleLoad(int);
int sysModuleUnload(int);
int sysModuleIsLoaded(int);

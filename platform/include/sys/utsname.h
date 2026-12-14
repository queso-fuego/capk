#ifndef _CAPK_SYS_UTSNAME_H
#define _CAPK_SYS_UTSNAME_H
/* uname: the kernel's names (the layout is the kernel's new_utsname). Apps may call it where
   /proc/version is closed to them. 0, or -1 with errno. */
#define SYS_NMLN 65
struct utsname {
    char sysname[SYS_NMLN];     /* "Linux" */
    char nodename[SYS_NMLN];
    char release[SYS_NMLN];     /* "6.1.99-android14-11-..." */
    char version[SYS_NMLN];     /* "#1 SMP PREEMPT ..." */
    char machine[SYS_NMLN];     /* "aarch64", "x86_64" */
    char domainname[SYS_NMLN];
};
int uname(struct utsname *buf);
#endif

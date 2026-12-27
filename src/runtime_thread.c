// SPDX-FileCopyrightText: Copyright 2026 bbport contributors
// SPDX-License-Identifier: GPL-2.0-or-later
/* Guest threads on host pthreads. Each guest thread owns a FreeBSD-style TCB
 * (variant II: static TLS below the TCB). The loader rewrites the eboot's
 * `mov rax, fs:[0]` into `mov rax, gs:[0]`, so GS base = guest TCB while glibc
 * keeps FS. Priorities/affinity are recorded, not enforced by a PS4 scheduler. */
#define _GNU_SOURCE
#include "runtime.h"
#include "../gpu/shim/bb_env.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <sched.h>
#include <setjmp.h>
#include <errno.h>
#include <unistd.h>
#include <sys/syscall.h>
#include <sys/mman.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <asm/prctl.h>
#include <signal.h>
#include <ucontext.h>
#endif
#define ERR(n) ((int32_t)(UINT32_C(0x80020000)|(n)))
#define ATTR_MAGIC UINT32_C(0x41545452)
#define STACK_MARGIN (256*1024)
#define MIN_STACK (64*1024)
#define DEFAULT_STACK (1024*1024)
#define DEFAULT_PRIO 700

typedef void *(ABI *GuestEntry)(void *);
typedef struct ThreadAttr {
    uint32_t magic;
    int detached, policy, prio, inherit;
    uint64_t stack, guard, affinity;
    struct ThreadAttr *next;
} ThreadAttr;
typedef struct GuestThread {
    /* Guest-visible TCB is allocated separately; this is the ScePthread handle. */
    uint64_t *tcb;
    unsigned char *tls_block;
    pthread_t host;
    GuestEntry entry;
    void *argument, *result;
    ThreadAttr attr;
    char name[32];
    int detached, finished, joined, host_owned, attached;
#ifdef _WIN32
    DWORD win_tid;
#else
    int linux_tid;
#endif
    jmp_buf exit_jump;
    struct GuestThread *next;
    unsigned char *stack_memory; /* the low stack it runs on (Windows: switched to at its start) */
    size_t stack_bytes;
} GuestThread;

static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static ThreadAttr *attributes;
static GuestThread *threads;
static _Thread_local GuestThread *current;
static _Thread_local int32_t guest_errno;
static const unsigned char *tls_template;
static uint64_t tls_filesz, tls_memsz, tls_align=16;
static size_t created, joined_count, exited;

void runtime_set_main_tls(const void *data,uint64_t filesz,uint64_t memsz,uint64_t align) {
    tls_template=data; tls_filesz=filesz; tls_memsz=memsz; tls_align=align ? align : 16;
}
static uint64_t tls_offset(void) { return (tls_memsz+tls_align-1)&~(tls_align-1); }
static void set_gs(void *base) {
#ifdef _WIN32
    bb_guest_tls_set(base); /* GS is the TEB: the game reads its TLS slot (bbport_posix_c.h) */
#else
    if (syscall(SYS_arch_prctl,ARCH_SET_GS,(unsigned long)base)) { perror("STOP: arch_prctl(ARCH_SET_GS)"); exit(21); }
#endif
}
/* Build TCB/static TLS for the calling host thread and point GS at it. */
static void attach(GuestThread *t) {
    uint64_t offset=tls_offset();
    size_t total=offset+256;
    unsigned char *block=aligned_alloc(64,(total+63)&~(size_t)63);
    if (!block) { fputs("Cannot allocate guest TLS\n",stderr); exit(1); }
    memset(block,0,total);
    if (tls_filesz) memcpy(block,tls_template,tls_filesz);
    uint64_t *tcb=(uint64_t *)(block+offset);
    static uint64_t dtv[3];
    tcb[0]=(uint64_t)(uintptr_t)tcb;         /* tcb_self */
    tcb[1]=(uint64_t)(uintptr_t)dtv;         /* tcb_dtv (static module only) */
    tcb[2]=(uint64_t)(uintptr_t)t;           /* tcb_thread */
    t->tls_block=block; t->tcb=tcb;
    set_gs(tcb);
    current=t;
#ifdef _WIN32
    t->win_tid=GetCurrentThreadId();
#else
    t->linux_tid=(int)syscall(SYS_gettid);
#endif
    __atomic_store_n(&t->attached,1,__ATOMIC_RELEASE);
}
/* A thread's record is its ScePthread handle, and the game packs handles into 40-bit fields: the
 * owner of Bloodborne's hybrid lock (guest 0x20368c0) is masked to 0xffffffffff and then compared
 * with the whole handle, so a handle above 40 bits never matches its own lock and the thread sleeps
 * on its semaphore forever (lamp travel hung at loading: issue/PR #193). Records come from low
 * memory (below 40 bits, zeroed), carved out of 256 KiB pieces; they are never freed. */
static GuestThread *low_record(void) {
    static pthread_mutex_t pool_lock=PTHREAD_MUTEX_INITIALIZER;
    static unsigned char *pool;
    static size_t left;
    const size_t size=(sizeof(GuestThread)+63)&~(size_t)63, piece=256*1024;
    void *record=NULL;
    pthread_mutex_lock(&pool_lock);
    if (left<size) {
        pool=runtime_low_map(piece,PROT_READ|PROT_WRITE);
        left=pool ? piece : 0;
    }
    if (left>=size) { record=pool; pool+=size; left-=size; }
    pthread_mutex_unlock(&pool_lock);
    return record;
}
static GuestThread *new_thread(void) {
    GuestThread *t=low_record();
    if (!t) {
        fputs("Runtime: no low memory for a thread record; its handle may not fit 40 bits\n",stderr);
        t=calloc(1,sizeof(*t));
    }
    if (!t) return NULL;
    t->attr=(ThreadAttr){.magic=ATTR_MAGIC,.policy=1,.prio=DEFAULT_PRIO,.stack=DEFAULT_STACK,.affinity=0x7f};
    return t;
}
static void publish(GuestThread *t) {
    pthread_mutex_lock(&lock); t->next=threads; threads=t; pthread_mutex_unlock(&lock);
}
/* Host threads that call into guest code without being created by the guest
 * (the main thread, test threads) get a record on first use. */
GuestThread *runtime_thread_current(void) {
    if (current) return current;
    GuestThread *t=new_thread();
    if (!t) { fputs("Cannot allocate guest thread\n",stderr); exit(1); }
    t->host=pthread_self(); t->host_owned=1;
    snprintf(t->name,sizeof(t->name),"host");
    attach(t); publish(t);
    return t;
}
/* Host threads that call guest code (HLE decoders invoking guest callbacks) need
 * a TCB/TLS like guest threads; the record lives until process exit. */
void runtime_thread_attach_host(const char *name) {
    GuestThread *t=runtime_thread_current();
    snprintf(t->name,sizeof(t->name),"%s",name ? name : "host");
}
void runtime_re_watch_now(uint64_t address);
void runtime_thread_attach_main(void) {
    GuestThread *t=runtime_thread_current();
    snprintf(t->name,sizeof(t->name),"main");
    /* BB_TLS_WATCH=<offset from the thread pointer> (reverse engineering): who writes that static
     * TLS variable of the main thread (reported when the game faults). */
    const char *watch=bb_env("BB_TLS_WATCH");
    if (watch && *watch) runtime_re_watch_now((uint64_t)(uintptr_t)((unsigned char *)t->tcb+strtoll(watch,NULL,0)));
}
static GuestThread *find_thread(void *handle) {
    GuestThread *found=NULL;
    pthread_mutex_lock(&lock);
    for (GuestThread *t=threads;t;t=t->next) if (t==handle) { found=t; break; }
    pthread_mutex_unlock(&lock);
    return found;
}
static ThreadAttr *find_attr(ThreadAttr **slot) {
    if (!slot || !*slot) return NULL;
    ThreadAttr *found=NULL;
    pthread_mutex_lock(&lock);
    for (ThreadAttr *a=attributes;a;a=a->next) if (a==*slot && a->magic==ATTR_MAGIC) { found=a; break; }
    pthread_mutex_unlock(&lock);
    return found;
}

static ABI void *thread_self(void) { return runtime_thread_current(); }
static ABI int32_t *guest_error(void) { return &guest_errno; }
int32_t *runtime_errno(void) { return &guest_errno; }

static ABI int32_t attr_init(ThreadAttr **out) {
    if (!out) return ERR(22);
    ThreadAttr *a=calloc(1,sizeof(*a));
    if (!a) return ERR(12);
    *a=(ThreadAttr){.magic=ATTR_MAGIC,.policy=1,.prio=DEFAULT_PRIO,.inherit=4,.stack=DEFAULT_STACK,.guard=4096,.affinity=0x7f};
    pthread_mutex_lock(&lock); a->next=attributes; attributes=a; pthread_mutex_unlock(&lock);
    *out=a; return 0;
}
static ABI int32_t attr_destroy(ThreadAttr **slot) {
    ThreadAttr *a=find_attr(slot);
    if (!a) return ERR(22);
    pthread_mutex_lock(&lock);
    ThreadAttr **link=&attributes;
    while (*link!=a) link=&(*link)->next;
    *link=a->next; a->magic=0;
    pthread_mutex_unlock(&lock);
    free(a); *slot=NULL; return 0;
}
static ABI int32_t attr_get(void *thread,ThreadAttr **out) {
    ThreadAttr *a=find_attr(out);
    if (!a || !thread) return ERR(22);
    GuestThread *t=find_thread(thread);
    if (!t) return ERR(3);
    ThreadAttr *next=a->next;
    *a=t->attr; a->magic=ATTR_MAGIC; a->next=next;
    a->detached=t->detached;
    return 0;
}
static ABI int32_t attr_set_stack(ThreadAttr **slot,uint64_t size) {
    ThreadAttr *a=find_attr(slot);
    if (!a || size<16384) return ERR(22);
    a->stack=size; return 0;
}
static ABI int32_t attr_set_stack_addr(ThreadAttr **slot,void *addr,uint64_t size) {
    (void)addr;
    return attr_set_stack(slot,size);
}
static ABI int32_t attr_get_stack(ThreadAttr **slot,uint64_t *size) {
    ThreadAttr *a=find_attr(slot);
    if (!a || !size) return ERR(22);
    *size=a->stack; return 0;
}
static ABI int32_t attr_set_detach(ThreadAttr **slot,int state) {
    ThreadAttr *a=find_attr(slot);
    if (!a || (state!=0 && state!=1)) return ERR(22);
    a->detached=state; return 0;
}
static ABI int32_t attr_get_detach(ThreadAttr **slot,int *state) {
    ThreadAttr *a=find_attr(slot);
    if (!a || !state) return ERR(22);
    *state=a->detached; return 0;
}
static ABI int32_t attr_set_policy(ThreadAttr **slot,int policy) {
    ThreadAttr *a=find_attr(slot);
    if (!a || policy<1 || policy>3) return ERR(22);
    a->policy=policy; return 0;
}
static ABI int32_t attr_set_inherit(ThreadAttr **slot,int inherit) {
    ThreadAttr *a=find_attr(slot);
    if (!a || (inherit!=0 && inherit!=4)) return ERR(22);
    a->inherit=inherit; return 0;
}
static ABI int32_t attr_set_param(ThreadAttr **slot,const int *param) {
    ThreadAttr *a=find_attr(slot);
    if (!a || !param) return ERR(22);
    a->prio=*param; return 0;
}
static ABI int32_t attr_get_param(ThreadAttr **slot,int *param) {
    ThreadAttr *a=find_attr(slot);
    if (!a || !param) return ERR(22);
    *param=a->prio; return 0;
}
static ABI int32_t attr_set_affinity(ThreadAttr **slot,uint64_t mask) {
    ThreadAttr *a=find_attr(slot);
    if (!a) return ERR(22);
    a->affinity=mask; return 0;
}
static ABI int32_t attr_affinity(ThreadAttr **slot,uint64_t *mask) {
    ThreadAttr *a=find_attr(slot);
    if (!a || !mask) return ERR(22);
    *mask=a->affinity; return 0;
}
static ABI int32_t attr_set_guard(ThreadAttr **slot,uint64_t size) {
    ThreadAttr *a=find_attr(slot);
    if (!a) return ERR(22);
    a->guard=size; return 0;
}

/* Linux thread names hold 15 characters; longer ones would be rejected. */
static void set_host_name(const char *name) {
    char host[16]={0};
    memcpy(host,name,strnlen(name,sizeof(host)-1));
    pthread_setname_np(pthread_self(),host);
#ifdef _WIN32
    bb_win32_set_thread_name(host);
#endif
}
static void run_guest(void *p) {
    GuestThread *t=p;
    if (!setjmp(t->exit_jump)) t->result=t->entry(t->argument);
}
void runtime_re_watch_thread(void);
static void *host_start(void *p) {
    GuestThread *t=p;
    attach(t);
    runtime_re_watch_thread();
    set_host_name(t->name);
#ifdef _WIN32
    /* winpthreads ignores a given stack: the guest runs on its low one, fully committed (the
     * game's frames skip Windows' guard pages). */
    if (t->stack_memory) bb_run_on_stack(run_guest,t,t->stack_memory,t->stack_memory+t->stack_bytes);
    else run_guest(t);
#else
    run_guest(t);
#endif
    runtime_thread_keys_cleanup();
    pthread_mutex_lock(&lock);
    __atomic_store_n(&t->attached,0,__ATOMIC_RELEASE);
    t->finished=1;
    ++exited;
    pthread_mutex_unlock(&lock);
    return t->result;
}
static int32_t create(GuestThread **out,ThreadAttr **attr_slot,GuestEntry entry,void *argument,const char *name) {
    if (!out || !entry) return ERR(22);
    ThreadAttr *a=NULL;
    if (attr_slot && !(a=find_attr(attr_slot))) return ERR(22);
    GuestThread *t=new_thread();
    if (!t) return ERR(12);
    if (a) { t->attr=*a; t->attr.next=NULL; }
    t->entry=entry; t->argument=argument; t->detached=t->attr.detached;
    snprintf(t->name,sizeof(t->name),"%s",name ? name : "guest");
    pthread_attr_t host;
    pthread_attr_init(&host);
    uint64_t stack=t->attr.stack<MIN_STACK ? MIN_STACK : t->attr.stack;
    /* Stacks below 1 TiB as on PS4; guest code may pack stack addresses. */
    size_t stack_bytes=(size_t)stack+STACK_MARGIN;
    void *stack_memory=runtime_low_map(stack_bytes,PROT_READ|PROT_WRITE);
    t->stack_memory=stack_memory; t->stack_bytes=stack_bytes;
#ifdef _WIN32
    pthread_attr_setstacksize(&host,256*1024); /* the host part only: the guest's is stack_memory */
#else
    if (stack_memory) pthread_attr_setstack(&host,stack_memory,stack_bytes);
    else pthread_attr_setstacksize(&host,stack_bytes);
#endif
    publish(t);
    /* Publish the handle before the thread can run and inspect itself. */
    *out=t;
    int e=pthread_create(&t->host,&host,host_start,t);
    pthread_attr_destroy(&host);
    if (e) { fprintf(stderr,"STOP: host pthread_create failed: %d\n",e); exit(21); }
    if (t->detached) pthread_detach(t->host);
    pthread_mutex_lock(&lock); ++created; pthread_mutex_unlock(&lock);
    printf("Runtime: guest thread '%s' created (stack=%llu, prio=%d)\n",t->name,(unsigned long long)stack,t->attr.prio);
    return 0;
}
static ABI int32_t thread_create(GuestThread **out,ThreadAttr **attr,GuestEntry entry,void *argument,const char *name) {
    return create(out,attr,entry,argument,name);
}
static ABI int32_t thread_join(GuestThread *t,void **result) {
    if (!find_thread(t) || t->host_owned) return ERR(3);
    if (t==current) return ERR(11);
    if (t->detached || t->joined) return ERR(22);
    t->joined=1;
    void *value=NULL;
    int e=pthread_join(t->host,&value);
    if (e) { fprintf(stderr,"STOP: host pthread_join failed: %d\n",e); exit(21); }
    if (result) *result=t->result;
    pthread_mutex_lock(&lock); ++joined_count; pthread_mutex_unlock(&lock);
    return 0;
}
static ABI int32_t thread_detach(GuestThread *t) {
    if (!find_thread(t)) return ERR(3);
    if (t->detached) return ERR(22);
    t->detached=1;
    if (!t->host_owned) pthread_detach(t->host);
    return 0;
}
static ABI __attribute__((noreturn)) void thread_exit(void *value) {
    GuestThread *t=runtime_thread_current();
    if (t->host_owned) { fputs("STOP: pthread_exit on host-owned/main thread\n",stderr); exit(21); }
    t->result=value;
    /* No host unwinder: guest frames have no registered FDEs. */
    longjmp(t->exit_jump,1);
}
/* pthread_exit for the online module's threads (gpu/bbnet20). */
__attribute__((noreturn)) void runtime_thread_exit(void *value) { thread_exit(value); }
static ABI int32_t thread_yield(void) { sched_yield(); return 0; }
static ABI int32_t thread_get_prio(GuestThread *t,int *prio) {
    if (!find_thread(t)) return ERR(3);
    if (!prio) return ERR(22);
    *prio=t->attr.prio; return 0;
}
static ABI int32_t thread_set_prio(GuestThread *t,int prio) {
    if (!find_thread(t)) return ERR(3);
    t->attr.prio=prio; return 0;
}
static ABI int32_t thread_set_affinity(GuestThread *t,uint64_t mask) {
    if (!find_thread(t)) return ERR(3);
    t->attr.affinity=mask; return 0;
}
static ABI int32_t thread_get_affinity(GuestThread *t,uint64_t *mask) {
    if (!find_thread(t)) return ERR(3);
    if (!mask) return ERR(22);
    *mask=t->attr.affinity; return 0;
}
static ABI int32_t thread_rename(GuestThread *t,const char *name) {
    if (!find_thread(t)) return ERR(3);
    if (!name) return ERR(22);
    snprintf(t->name,sizeof(t->name),"%s",name);
    if (t==current) set_host_name(t->name);
    return 0;
}
static ABI int32_t thread_get_name(GuestThread *t,char *name) {
    if (!find_thread(t)) return ERR(3);
    if (!name) return ERR(22);
    memcpy(name,t->name,sizeof(t->name));
    return 0;
}
static ABI int32_t thread_equal(GuestThread *a,GuestThread *b) { return a==b; }

/* POSIX (libScePosix) variants return positive errno values. */
static int32_t posix(int32_t r) { return r ? (int32_t)((uint32_t)r&0xffff) : 0; }
static ABI int32_t posix_attr_init(ThreadAttr **a) { return posix(attr_init(a)); }
static ABI int32_t posix_attr_destroy(ThreadAttr **a) { return posix(attr_destroy(a)); }
static ABI int32_t posix_attr_set_detach(ThreadAttr **a,int s) { return posix(attr_set_detach(a,s)); }
static ABI int32_t posix_attr_set_stack(ThreadAttr **a,uint64_t s) { return posix(attr_set_stack(a,s)); }
static ABI int32_t posix_attr_set_param(ThreadAttr **a,const int *p) { return posix(attr_set_param(a,p)); }
static ABI int32_t posix_create(GuestThread **t,ThreadAttr **a,GuestEntry e,void *arg) { return posix(create(t,a,e,arg,"posix")); }
static ABI int32_t posix_create_name(GuestThread **t,ThreadAttr **a,GuestEntry e,void *arg,const char *name) { return posix(create(t,a,e,arg,name)); }
static ABI int32_t posix_join(GuestThread *t,void **r) { return posix(thread_join(t,r)); }

int32_t runtime_thread_spawn(void **out,void *(ABI *entry)(void *),void *argument,uint64_t stack,const char *name) {
    ThreadAttr *attr=NULL;
    int32_t r=attr_init(&attr);
    if (!r && stack) r=attr_set_stack(&attr,stack);
    if (!r) r=create((GuestThread **)out,&attr,entry,argument,name);
    if (attr) attr_destroy(&attr);
    return posix(r);
}
int32_t runtime_thread_join_spawned(void *thread,void **result) {
    return posix(thread_join((GuestThread *)thread,result));
}

uintptr_t runtime_thread_resolve(const char *name) {
    static const struct { const char *nid; void *fn; } table[]={
        {"aI+OeCz8xrQ#p#J",thread_self}, {"EotR8a3ASf4#I#J",thread_self},
        {"9BcDykPmo1I#p#J",guest_error},
        {"nsYoNRywwNg#p#J",attr_init}, {"62KCwEMmzcM#p#J",attr_destroy},
        {"x1X76arYMxU#p#J",attr_get}, {"8+s5BzZjxSg#p#J",attr_affinity},
        {"UTXzJbWhhTE",attr_set_stack}, {"Bvn74vj6oLo",attr_set_stack_addr}, {"-Wreprtu0Qs",attr_set_detach},
        {"4+h9EzwKF4I",attr_set_policy}, {"DzES9hQF4f4",attr_set_param},
        {"3qxgM4ezETA",attr_set_affinity}, {"eXbUSpEaTsA",attr_set_inherit},
        {"JaRMy+QcpeU",attr_get_detach}, {"-fA+7ZlGDQs",attr_get_stack},
        {"FXPWHNk8Of0",attr_get_param}, {"El+cQ20DynU",attr_set_guard},
        {"6UgtwV+0zb4",thread_create}, {"onNY9Byn-W8",thread_join},
        {"4qGrR6eoP9Y",thread_detach}, {"3kg7rT0NQIs",thread_exit},
        {"T72hz6ffq08",thread_yield}, {"1tKyG7RlMJo",thread_get_prio},
        {"W0Hpm2X0uPE",thread_set_prio}, {"bt3CTBKmGyI",thread_set_affinity}, {"rcrVFJsQWRY",thread_get_affinity},
        {"GBUY7ywdULE",thread_rename}, {"How7B8Oet6k",thread_get_name}, {"3PtV6p3QNX4",thread_equal},
        {"wtkt-teR1so",posix_attr_init}, {"zHchY8ft5pk",posix_attr_destroy},
        {"E+tyo3lp5Lw",posix_attr_set_detach}, {"2Q0z6rnBrTE",posix_attr_set_stack},
        {"euKRgm0Vn2M",posix_attr_set_param}, {"OxhIB8LB-PQ",posix_create},
        {"Jmi+9w9u0E4",posix_create_name}, {"h9CcP3J0oVM",posix_join},
        {"FJrT5LuUBAU",thread_exit},
    };
    for (size_t i=0;i<sizeof(table)/sizeof(*table);++i) {
        const size_t nlen=strcspn(table[i].nid,"#");
        const size_t inlen=strcspn(name,"#");
        if (inlen==nlen && !strncmp(name,table[i].nid,nlen)) return (uintptr_t)table[i].fn;
    }
    return 0;
}
static int rip_in_guards(uintptr_t rip, const uintptr_t *starts, const size_t *lens, int count) {
    for (int i = 0; i < count; ++i) {
        if (rip >= starts[i] && (rip - starts[i]) < lens[i]) return 1;
    }
    return 0;
}

#ifndef _WIN32
static uintptr_t g_pause_guard_starts[32];
static size_t g_pause_guard_lens[32];
static int g_pause_guard_count;
static int g_pause_release;
static int g_paused_count;
static int g_pause_rip_conflict;
static pthread_once_t g_pause_sig_once = PTHREAD_ONCE_INIT;

static void pause_signal_handler(int sig, siginfo_t *info, void *ucontext) {
    (void)sig;
    (void)info;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if (ucontext) {
        uintptr_t rip = (uintptr_t)((ucontext_t *)ucontext)->uc_mcontext.gregs[REG_RIP];
        if (rip_in_guards(rip, g_pause_guard_starts, g_pause_guard_lens, g_pause_guard_count)) {
            __atomic_store_n(&g_pause_rip_conflict, 1, __ATOMIC_RELEASE);
        }
    }
    __atomic_fetch_add(&g_paused_count, 1, __ATOMIC_ACQ_REL);
    while (__atomic_load_n(&g_pause_release, __ATOMIC_ACQUIRE) == 0) {
        __asm__ volatile("pause");
    }
    __atomic_fetch_sub(&g_paused_count, 1, __ATOMIC_ACQ_REL);
}

static void install_pause_signal(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = pause_signal_handler;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGUSR1, &sa, NULL);
}
#endif

int runtime_thread_with_guests_paused(int (*fn)(void *ctx), void *ctx,
                                      const uintptr_t *guard_starts, const size_t *guard_lens,
                                      int guard_count) {
    if (!fn) return 0;
    if (guard_count < 0) guard_count = 0;
    if (guard_count > 32) guard_count = 32;
#ifdef _WIN32
    const DWORD self_tid = GetCurrentThreadId();
    for (int attempt = 0; attempt < 32; ++attempt) {
        HANDLE handles[256];
        int count = 0;
        int open_failed = 0;
        pthread_mutex_lock(&lock);
        for (GuestThread *t = threads; t; t = t->next) {
            if (t->finished || !__atomic_load_n(&t->attached, __ATOMIC_ACQUIRE)) continue;
            if (t->win_tid == 0 || t->win_tid == self_tid) continue;
            if (count >= 256) { open_failed = 1; break; }
            HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, t->win_tid);
            if (!h) {
                if (GetLastError() == ERROR_INVALID_PARAMETER) continue; /* thread just exited */
                open_failed = 1;
                break;
            }
            if (SuspendThread(h) == (DWORD)-1) {
                CloseHandle(h);
                if (GetLastError() == ERROR_ACCESS_DENIED || GetLastError() == ERROR_INVALID_PARAMETER) continue;
                open_failed = 1;
                break;
            }
            handles[count++] = h;
        }
        int conflict = 0;
        if (!open_failed) {
            for (int i = 0; i < count; ++i) {
                CONTEXT tc;
                memset(&tc, 0, sizeof(tc));
                tc.ContextFlags = CONTEXT_CONTROL;
                if (!GetThreadContext(handles[i], &tc)) {
                    open_failed = 1;
                    break;
                }
                if (rip_in_guards((uintptr_t)tc.Rip, guard_starts, guard_lens, guard_count)) {
                    conflict = 1;
                    break;
                }
            }
        }
        if (open_failed) {
            for (int i = 0; i < count; ++i) {
                ResumeThread(handles[i]);
                CloseHandle(handles[i]);
            }
            pthread_mutex_unlock(&lock);
            return 0;
        }
        if (conflict) {
            for (int i = 0; i < count; ++i) {
                ResumeThread(handles[i]);
                CloseHandle(handles[i]);
            }
            pthread_mutex_unlock(&lock);
            Sleep(1);
            continue;
        }
        int rc = fn(ctx);
        for (int i = 0; i < count; ++i) {
            ResumeThread(handles[i]);
            CloseHandle(handles[i]);
        }
        pthread_mutex_unlock(&lock);
        return rc;
    }
    return 0;
#else
    pthread_once(&g_pause_sig_once, install_pause_signal);
    const int self_tid = (int)syscall(SYS_gettid);
    const pid_t pid = getpid();
    for (int attempt = 0; attempt < 32; ++attempt) {
        pthread_mutex_lock(&lock);
        g_pause_guard_count = guard_count;
        for (int i = 0; i < guard_count; ++i) {
            g_pause_guard_starts[i] = guard_starts[i];
            g_pause_guard_lens[i] = guard_lens[i];
        }
        __atomic_store_n(&g_pause_rip_conflict, 0, __ATOMIC_RELAXED);
        __atomic_store_n(&g_pause_release, 0, __ATOMIC_RELAXED);
        __atomic_store_n(&g_paused_count, 0, __ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_RELEASE);

        int expected = 0;
        int send_failed = 0;
        for (GuestThread *t = threads; t; t = t->next) {
            if (t->finished || !__atomic_load_n(&t->attached, __ATOMIC_ACQUIRE)) continue;
            if (t->linux_tid <= 0 || t->linux_tid == self_tid) continue;
            if (syscall(SYS_tgkill, pid, t->linux_tid, SIGUSR1) == 0) {
                ++expected;
            } else if (errno != ESRCH) {
                send_failed = 1;
                break;
            }
        }
        int timed_out = 0;
        if (!send_failed && expected > 0) {
            const uint64_t deadline = runtime_wait_clock() + 100000000ull; /* 100 ms */
            while (__atomic_load_n(&g_paused_count, __ATOMIC_ACQUIRE) < expected) {
                if (runtime_wait_clock() >= deadline) {
                    timed_out = 1;
                    break;
                }
                sched_yield();
            }
        }
        int conflict = __atomic_load_n(&g_pause_rip_conflict, __ATOMIC_ACQUIRE);
        int rc = 0;
        if (!send_failed && !timed_out && !conflict) {
            rc = fn(ctx);
        }
        __atomic_store_n(&g_pause_release, 1, __ATOMIC_RELEASE);
        while (__atomic_load_n(&g_paused_count, __ATOMIC_ACQUIRE) > 0) {
            sched_yield();
        }
        pthread_mutex_unlock(&lock);
        if (send_failed || timed_out) return 0;
        if (conflict) {
            usleep(1000);
            continue;
        }
        return rc;
    }
    return 0;
#endif
}

void runtime_thread_report(void) {
    pthread_mutex_lock(&lock);
    printf("Runtime: guest threads created=%zu, exited=%zu, joined=%zu\n",created,exited,joined_count);
    pthread_mutex_unlock(&lock);
}

/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* The actual OHOS loader and anonymous memory helper execute with real x86-64 ELF fixtures and worker threads.
   Only the instruction-publication backend is substituted. This is not ARM64/HongMeng device execution. */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#if !defined(__linux__) || !defined(__x86_64__)
#error This test executes synthetic x86-64 ELF functions on a Linux host.
#endif
#define __OHOS__ 1
#define __aarch64__ 1
#ifndef SNX_CODE_LOADER_SOURCE
#define SNX_CODE_LOADER_SOURCE "../src/common/cpu/recompiler/loader/code_loader.c"
#endif
#include SNX_CODE_LOADER_SOURCE
#include "common/cpu/recompiler/loader/code_publish_ohos.h"

enum Fault { NONE, PREPARE, RESERVE, BEGIN_CODE, BEGIN_RODATA, SEAL_CODE, SEAL_RODATA, DATA_PROTECT, SYNC };
enum { MAX_PAGES=1024, MAX_FDS=16 };
typedef struct { int prot,live; } Page;
static struct {
    enum Fault point;
    int number,hit,strategy,discard_failure,discard_hit,all_exec_denied;
    int registration,sync,flush,bad,rwx,live_changed,file_exec_denied,memfd_calls;
    int begin_code,begin_rodata,seal_code,seal_rodata,discards,freeing,unmapped;
    int fds[MAX_FDS],fd_balance;
    void* base; size_t size,page;
    Page pages[MAX_PAGES]; SnxCodeLoader* loader;
} inject;
static int checks,failures;
static void check(int condition,const char* what) {
    ++checks; if(!condition) { fprintf(stdout,"FAIL: %s\n",what); ++failures; }
}
static int fail(enum Fault point) {
    if(inject.point!=point || inject.hit) return 0;
    inject.hit=1; errno=inject.number; return 1;
}
static void reset(enum Fault point,int number) {
    memset(&inject,0,sizeof inject);
    for(size_t i=0;i<MAX_FDS;++i) inject.fds[i]=-1;
    inject.point=point; inject.number=number; inject.strategy=SNX_OHOS_PUBLISH_RENDEZVOUS;
    inject.page=(size_t)sysconf(_SC_PAGESIZE);
}
static int inside(void* at,size_t size) {
    uintptr_t p=(uintptr_t)at,b=(uintptr_t)inject.base;
    return inject.base && p>=b && p-b<=inject.size && size<=inject.size-(p-b);
}
static int region_of(void* at) {
    if(!inject.loader) return -1;
    size_t offset=(size_t)((uintptr_t)at-(uintptr_t)inject.base);
    return offset>=inject.loader->region[SNX_CODE_DATA].start ? SNX_CODE_DATA
        : offset>=inject.loader->region[SNX_CODE_RODATA].start ? SNX_CODE_RODATA : SNX_CODE_TEXT;
}
static int allowed(void* at,size_t size,int prot,int replace) {
    if((prot&(PROT_WRITE|PROT_EXEC))==(PROT_WRITE|PROT_EXEC)) { ++inject.rwx; errno=EACCES; return 0; }
    if(!inside(at,size)) return 1;
    if((uintptr_t)at%inject.page || size%inject.page) { ++inject.bad; errno=EINVAL; return 0; }
    size_t begin=((uintptr_t)at-(uintptr_t)inject.base)/inject.page,end=begin+size/inject.page;
    if(end>MAX_PAGES) abort();
    for(size_t i=begin;i<end;++i) {
        Page* p=&inject.pages[i];
        if(p->live && (replace || (prot&PROT_WRITE) || (prot&p->prot)!=p->prot)) {
            ++inject.live_changed; errno=EACCES; return 0;
        }
    }
    return 1;
}
static void protection_changed(void* at,size_t size,int prot) {
    if(!inside(at,size)) return;
    size_t begin=((uintptr_t)at-(uintptr_t)inject.base)/inject.page,end=begin+size/inject.page;
    if(end>MAX_PAGES) abort();
    for(size_t i=begin;i<end;++i) inject.pages[i].prot=prot;
}
long __real_syscall(long number,...);
long __wrap_syscall(long number,...) {
    va_list ap; va_start(ap,number);
    if(number!=SYS_memfd_create) { fprintf(stdout,"unexpected syscall %ld\n",number); abort(); }
    const char* name=va_arg(ap,const char*); unsigned flags=va_arg(ap,unsigned);
    ++inject.memfd_calls; long result=__real_syscall(number,name,flags);
    if(result>=0) {
        size_t i=0; while(i<MAX_FDS && inject.fds[i]>=0) ++i; if(i==MAX_FDS) abort();
        inject.fds[i]=(int)result; ++inject.fd_balance;
    }
    va_end(ap); return result;
}
int __real_close(int fd);
int __wrap_close(int fd) {
    for(size_t i=0;i<MAX_FDS;++i) if(inject.fds[i]==fd) { inject.fds[i]=-1; --inject.fd_balance; break; }
    return __real_close(fd);
}
void* __real_mmap(void* at,size_t size,int prot,int flags,int fd,off_t offset);
void* __wrap_mmap(void* at,size_t size,int prot,int flags,int fd,off_t offset) {
    if(!allowed(at,size,prot,(flags&MAP_FIXED)!=0)) return MAP_FAILED;
    if((prot&PROT_EXEC) && (fd>=0 || inject.all_exec_denied)) {
        if(fd>=0) ++inject.file_exec_denied;
        errno=EACCES; return MAP_FAILED;
    }
    int reserve=!at && fd<0 && prot==PROT_NONE;
    if(reserve && fail(RESERVE)) return MAP_FAILED;
    void* result=__real_mmap(at,size,prot,flags,fd,offset);
    if(result!=MAP_FAILED) {
        if(reserve) {
            if(inject.base && !inject.unmapped) ++inject.bad;
            inject.base=result; inject.size=size; if(size/inject.page>MAX_PAGES) abort();
        }
        protection_changed(result,size,prot);
    }
    return result;
}
int __real_mprotect(void* at,size_t size,int prot);
int __wrap_mprotect(void* at,size_t size,int prot) {
    if(!allowed(at,size,prot,0)) return -1;
    if(inject.all_exec_denied && (prot&PROT_EXEC)) { errno=EACCES; return -1; }
    int region=region_of(at); enum Fault point=DATA_PROTECT;
    if (prot == PROT_NONE && inside(at,size)) {
        ++inject.discards;
        if(inject.discard_failure && !inject.discard_hit) { inject.discard_hit=1; errno=EIO; return -1; }
    } else if(region==SNX_CODE_TEXT || region==SNX_CODE_RODATA) {
        if(prot==(PROT_READ|PROT_WRITE)) {
            point=region==SNX_CODE_TEXT ? BEGIN_CODE : BEGIN_RODATA;
            if(region==SNX_CODE_TEXT) ++inject.begin_code; else ++inject.begin_rodata;
            if(fail(point)) {
                /* A protection operation may modify a prefix before reporting an error. Recovery must cover even
                   the attempted range whose begin did not report success. Never touch earlier published pages. */
                if(__real_mprotect(at,inject.page,prot)) abort();
                protection_changed(at,inject.page,prot); errno=inject.number; return -1;
            }
        } else if(region==SNX_CODE_TEXT && prot==(PROT_READ|PROT_EXEC)) { point=SEAL_CODE; ++inject.seal_code; }
        else if(region==SNX_CODE_RODATA && prot==PROT_READ) { point=SEAL_RODATA; ++inject.seal_rodata; }
        else ++inject.bad;
    }
    if(prot!=PROT_NONE && fail(point)) return -1;
    int result=__real_mprotect(at,size,prot);
    if(!result) protection_changed(at,size,prot);
    return result;
}
int __real_munmap(void* at,size_t size);
int __wrap_munmap(void* at,size_t size) {
    if(!inject.freeing && inside(at,size)) {
        size_t start=((uintptr_t)at-(uintptr_t)inject.base)/inject.page;
        for(size_t i=start;i<start+size/inject.page;++i) if(inject.pages[i].live) ++inject.live_changed;
    }
    int result=__real_munmap(at,size);
    if(!result && at==inject.base && size==inject.size) inject.unmapped=1;
    return result;
}
void __real_snx_vm_flush_code(void* at,size_t size);
void __wrap_snx_vm_flush_code(void* at,size_t size) { ++inject.flush; __real_snx_vm_flush_code(at,size); }
int snx_ohos_code_publish_prepare(char* error,size_t size) {
    ++inject.registration;
    if(fail(PREPARE)) { snprintf(error,size,"test prepare refused: errno=%d (%s)",errno,strerror(errno)); return 0; }
    return inject.strategy;
}
int snx_ohos_code_publish(int strategy,void* writable,void* executable,size_t bytes,char* error,size_t size) {
    ++inject.sync;
    if(strategy!=inject.strategy || !bytes || !inside(executable,bytes)) ++inject.bad;
    if(inside(executable,bytes)) {
        size_t p=((uintptr_t)executable-(uintptr_t)inject.base)/inject.page;
        if(inject.pages[p].prot!=(PROT_READ|PROT_EXEC)) ++inject.bad;
    }
    __wrap_snx_vm_flush_code(writable,bytes);
    if(writable!=executable) __wrap_snx_vm_flush_code(executable,bytes);
    if(fail(SYNC)) { snprintf(error,size,"test publish refused: errno=%d (%s)",errno,strerror(errno)); return -1; }
    return 0;
}

typedef struct {
    Elf64_Ehdr head; unsigned char text[65536]; uint32_t read_only; unsigned char ro_padding[65532]; uint64_t value;
    Elf64_Sym symbols[5]; Elf64_Rela relocations[2]; char strings[80],section_names[80]; Elf64_Shdr sections[8];
} Fixture;
static size_t section_name(Fixture* f,const char* name) {
    for(size_t i=1;i<sizeof f->section_names && f->section_names[i];i+=strlen(f->section_names+i)+1)
        if(!strcmp(f->section_names+i,name)) return i;
    abort();
}
static void fixture(Fixture* f,const char* name,int call_previous) {
    memset(f,0,sizeof *f); memcpy(f->head.e_ident,ELFMAG,SELFMAG);
    f->head.e_ident[EI_CLASS]=ELFCLASS64; f->head.e_ident[EI_DATA]=ELFDATA2LSB; f->head.e_ident[EI_VERSION]=EV_CURRENT;
    f->head.e_type=ET_REL; f->head.e_machine=EM_X86_64; f->head.e_version=EV_CURRENT; f->head.e_ehsize=sizeof(Elf64_Ehdr);
    f->head.e_shoff=offsetof(Fixture,sections); f->head.e_shentsize=sizeof(Elf64_Shdr); f->head.e_shnum=8; f->head.e_shstrndx=6;
    static const char names[]="\0.text\0.rodata\0.data\0.symtab\0.strtab\0.shstrtab\0.rela.text";
    memcpy(f->section_names,names,sizeof names); strcpy(f->strings+1,name); size_t n=strlen(name)+2;
    size_t value_name=n; strcpy(f->strings+n,"value"); n+=6;
    size_t ro_name=n; strcpy(f->strings+n,"read_only"); n+=10;
    size_t previous_name=n; strcpy(f->strings+n,"answer");
    f->value=123; f->read_only=7; size_t text_size=call_previous ? 20 : 6;
    if(!call_previous) memcpy(f->text,"\xb8\x2a\0\0\0\xc3",6);
    else {
        /* Preserve SysV stack alignment across the cross-load call. */
        static const unsigned char body[]={0x48,0x83,0xec,8,0xe8,0,0,0,0,0x03,0x05,0,0,0,0,0x48,0x83,0xc4,8,0xc3};
        memcpy(f->text,body,sizeof body);
        f->relocations[0]=(Elf64_Rela){.r_offset=5,.r_info=ELF64_R_INFO(4,R_X86_64_PLT32),.r_addend=-4};
        f->relocations[1]=(Elf64_Rela){.r_offset=11,.r_info=ELF64_R_INFO(2,R_X86_64_PC32),.r_addend=-4};
    }
    f->sections[1]=(Elf64_Shdr){.sh_name=(Elf64_Word)section_name(f,".text"),.sh_type=SHT_PROGBITS,
        .sh_flags=SHF_ALLOC|SHF_EXECINSTR,.sh_offset=offsetof(Fixture,text),.sh_size=text_size,.sh_addralign=1};
    f->sections[2]=(Elf64_Shdr){.sh_name=(Elf64_Word)section_name(f,".rodata"),.sh_type=SHT_PROGBITS,
        .sh_flags=SHF_ALLOC,.sh_offset=offsetof(Fixture,read_only),.sh_size=4,.sh_addralign=4};
    f->sections[3]=(Elf64_Shdr){.sh_name=(Elf64_Word)section_name(f,".data"),.sh_type=SHT_PROGBITS,
        .sh_flags=SHF_ALLOC|SHF_WRITE,.sh_offset=offsetof(Fixture,value),.sh_size=8,.sh_addralign=8};
    f->sections[4]=(Elf64_Shdr){.sh_name=(Elf64_Word)section_name(f,".symtab"),.sh_type=SHT_SYMTAB,
        .sh_offset=offsetof(Fixture,symbols),.sh_size=(call_previous?5:4)*sizeof(Elf64_Sym),.sh_link=5,.sh_info=3,
        .sh_addralign=8,.sh_entsize=sizeof(Elf64_Sym)};
    f->sections[5]=(Elf64_Shdr){.sh_name=(Elf64_Word)section_name(f,".strtab"),.sh_type=SHT_STRTAB,
        .sh_offset=offsetof(Fixture,strings),.sh_size=sizeof f->strings,.sh_addralign=1};
    f->sections[6]=(Elf64_Shdr){.sh_name=(Elf64_Word)section_name(f,".shstrtab"),.sh_type=SHT_STRTAB,
        .sh_offset=offsetof(Fixture,section_names),.sh_size=sizeof f->section_names,.sh_addralign=1};
    f->sections[7]=(Elf64_Shdr){.sh_name=(Elf64_Word)section_name(f,".rela.text"),.sh_type=SHT_RELA,
        .sh_offset=offsetof(Fixture,relocations),.sh_size=call_previous?sizeof f->relocations:0,
        .sh_link=4,.sh_info=1,.sh_addralign=8,.sh_entsize=sizeof(Elf64_Rela)};
    f->symbols[1]=(Elf64_Sym){.st_name=(Elf64_Word)value_name,.st_info=ELF64_ST_INFO(STB_LOCAL,STT_OBJECT),.st_shndx=3,.st_size=8};
    f->symbols[2]=(Elf64_Sym){.st_name=(Elf64_Word)ro_name,.st_info=ELF64_ST_INFO(STB_LOCAL,STT_OBJECT),.st_shndx=2,.st_size=4};
    f->symbols[3]=(Elf64_Sym){.st_name=1,.st_info=ELF64_ST_INFO(STB_GLOBAL,STT_FUNC),.st_shndx=1,.st_size=text_size};
    if(call_previous) f->symbols[4]=(Elf64_Sym){.st_name=(Elf64_Word)previous_name,.st_info=ELF64_ST_INFO(STB_GLOBAL,STT_FUNC)};
}
static SnxCodeLoader* arena(char* error,size_t size) {
    const size_t need[3]={4096,4096,4096}; SnxCodeLoader* loader=snx_code_loader_new_regions(need,error,size);
    inject.loader=loader; return loader;
}
static int execute(SnxU64 address) { int(*function)(void); uintptr_t at=(uintptr_t)address; memcpy(&function,&at,sizeof function); return function(); }
static int load_fixture(SnxCodeLoader* loader,Fixture* f,const char* name,SnxU64* address,char* error,size_t size) {
    SnxLinkInput input={.data=(const unsigned char*)f,.size=sizeof *f,.name="anonymous W^X fixture"};
    return snx_code_load(loader,&input,1,&name,1,address,error,size);
}
static void live_pages(SnxCodeLoader* loader) {
    for(int region=SNX_CODE_TEXT;region<=SNX_CODE_RODATA;++region) {
        SnxCodeRegion* r=&loader->region[region];
        check(r->used%inject.page==0,"successful code and rodata watermarks end at a page boundary");
        for(size_t offset=r->start;offset<r->start+r->used;offset+=inject.page) {
            Page* p=&inject.pages[offset/inject.page];
            check(p->prot==(PROT_READ|(region==SNX_CODE_TEXT?PROT_EXEC:0)),"committed code is RX and committed rodata is R");
            p->live=1;
        }
    }
}
static void unpublished_none(SnxCodeLoader* loader) {
    int clear=1;
    for(int region=SNX_CODE_TEXT;region<=SNX_CODE_RODATA;++region) {
        SnxCodeRegion* r=&loader->region[region];
        for(size_t offset=r->start;offset<r->start+r->size;offset+=inject.page) {
            Page* p=&inject.pages[offset/inject.page];
            if(!p->live && p->prot!=PROT_NONE) clear=0;
        }
    }
    check(clear,"failed load restores all unpublished code/rodata pages to PROT_NONE");
}
static void release_loader(SnxCodeLoader* loader) {
    inject.freeing=1; snx_code_loader_free(loader); inject.freeing=0;
    unsigned char present;
    check(!inject.base || (mincore(inject.base,inject.page,&present)==-1 && errno==ENOMEM),"free releases complete arena");
    check(!inject.fd_balance,"no backing descriptor is leaked");
    check(!inject.rwx && !inject.live_changed,"no RWX request or mutation of already published pages");
    check(!inject.bad,"mapping and publication arguments remain valid"); inject.loader=NULL;
}
static double seconds(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return t.tv_sec+t.tv_nsec/1e9; }
typedef struct { pthread_t thread; SnxU64 address; _Atomic int stop,bad; _Atomic unsigned long calls; } Worker;
static void* work(void* opaque) {
    Worker* w=opaque;
    while(!atomic_load_explicit(&w->stop,memory_order_relaxed)) {
        if(execute(w->address)!=42) atomic_store(&w->bad,1);
        atomic_fetch_add_explicit(&w->calls,1,memory_order_relaxed);
    }
    return NULL;
}
static void progress(Worker* w) {
    unsigned long before=atomic_load(&w->calls); double deadline=seconds()+2;
    while(atomic_load(&w->calls)<=before+100 && seconds()<deadline) sched_yield();
    check(atomic_load(&w->calls)>before+100 && !atomic_load(&w->bad),"worker keeps executing previously published code");
}
static void start_worker(Worker* w,SnxU64 address) {
    memset(w,0,sizeof *w); w->address=address; if(pthread_create(&w->thread,NULL,work,w)) abort(); progress(w);
}
static void stop_worker(Worker* w) {
    atomic_store(&w->stop,1); if(pthread_join(w->thread,NULL)) abort(); check(!atomic_load(&w->bad),"worker returned the old value throughout");
}
static void failed_transaction(SnxCodeLoader* loader,SnxU64 address,const char* name,size_t used) {
    SnxU64 found=0; check(address==0x12345678u,"failed load publishes no output address");
    check(!snx_code_lookup(loader,name,&found),"failed load publishes no named symbol");
    check(snx_code_used(loader)==used,"failed load commits no region usage");
}
int main(int argc,char** argv) {
    alarm(30); char error[1024]="";
    if(argc==2 && !strcmp(argv[1],"legacy-memfd-baseline")) {
        reset(NONE,0); SnxCodeLoader* loader=arena(error,sizeof error);
        check(!loader && inject.file_exec_denied && inject.memfd_calls,"old actual loader reaches denied file-backed RX mapping");
        check(strstr(error,"mmap executable view") && strstr(error,"errno=13"),"old actual loader reports expected EACCES stage");
        release_loader(loader);
        printf("%s: legacy baseline: %d checks, %d failures; %s\n",failures?"FAIL":"PASS",checks,failures,error); return failures?1:0;
    }
    check(argc==1,"normal suite has no unexpected arguments"); const int errors[]={EACCES,EPERM,ENOSYS,EINVAL};
    for(size_t i=0;i<sizeof errors/sizeof errors[0];++i) {
        reset(PREPARE,errors[i]); SnxCodeLoader* loader=arena(error,sizeof error);
        check(!loader && inject.hit && !inject.base,"failed preparation rejects before arena allocation");
        check(strstr(error,"prepare refused") && strstr(error,strerror(errors[i])),"prepare errno remains visible"); release_loader(loader);
    }
    reset(RESERVE,ENOMEM); SnxCodeLoader* loader=arena(error,sizeof error);
    check(!loader && inject.hit && strstr(error,"reserve"),"reservation failure is reported"); release_loader(loader);
    const enum Fault faults[]={BEGIN_CODE,BEGIN_RODATA,SEAL_CODE,SEAL_RODATA,DATA_PROTECT,SYNC};
    for(size_t i=0;i<sizeof faults/sizeof faults[0];++i) {
        reset(NONE,0); inject.strategy=i&1?SNX_OHOS_PUBLISH_SYNC_CORE:SNX_OHOS_PUBLISH_RENDEZVOUS;
        loader=arena(error,sizeof error); check(loader!=NULL,"anonymous arena exists despite file-backed execution denial");
        if(!loader) { fprintf(stdout,"arena error: %s\n",error); continue; }
        Fixture first,later; fixture(&first,"answer",0); fixture(&later,"later",1);
        if(faults[i]==DATA_PROTECT) later.sections[3].sh_addralign=inject.page;
        SnxU64 ready=0,incoming=0x12345678u;
        check(!load_fixture(loader,&first,"answer",&ready,error,sizeof error),"first real ELF load succeeds");
        if(!ready) { fprintf(stdout,"first load: %s\n",error); release_loader(loader); continue; }
        check(execute(ready)==42,"first real function executes"); live_pages(loader);
        unsigned char prior[4096]; check(inject.page==sizeof prior,"host page size is 4096"); memcpy(prior,(void*)(uintptr_t)ready,sizeof prior);
        Worker worker; start_worker(&worker,ready); size_t used=snx_code_used(loader);
        inject.point=faults[i]; inject.number=EACCES; inject.hit=0;
        int result=load_fixture(loader,&later,"later",&incoming,error,sizeof error);
        check(result<0 && inject.hit,"requested mapping/sealing/publication fault is reached and refuses load");
        check(error[0] && strstr(error,"errno="),"failure preserves concrete numeric errno");
        if(faults[i]==BEGIN_CODE || faults[i]==BEGIN_RODATA)
            check(strstr(error,"operation=begin.mprotect") && strstr(error,"prot=0x3") && strstr(error,"flags=0"),
                  "begin diagnostic identifies the actual anonymous RW protection operation");
        else if(faults[i]==SEAL_CODE || faults[i]==SEAL_RODATA)
            check(strstr(error,"operation=seal.mprotect") && strstr(error,faults[i]==SEAL_CODE?"prot=0x5":"prot=0x1") &&
                  strstr(error,"flags=0"),"seal diagnostic identifies the actual RX or R protection operation");
        else if(faults[i]==DATA_PROTECT)
            check(strstr(error,"mprotect data") && strstr(error,"prot=0x3"),"data diagnostic remains distinct from code sealing");
        else check(strstr(error,"publish refused")!=NULL,"synchronization failure remains distinct from mapping failure");
        failed_transaction(loader,incoming,"later",used); unpublished_none(loader); progress(&worker);
        check(!memcmp(prior,(void*)(uintptr_t)ready,sizeof prior),"failed load does not alter earlier code bytes");
        inject.point=NONE;
        check(!load_fixture(loader,&later,"later",&incoming,error,sizeof error),"retry after safe rollback succeeds");
        if(incoming!=0x12345678u) {
            check(execute(incoming)==49,"later function calls prior symbol and reads relocated read-only data");
            check(incoming/inject.page!=ready/inject.page,"tiny consecutive loads occupy different executable pages");
        }
        progress(&worker); live_pages(loader); stop_worker(&worker);
        check(!inject.memfd_calls && !inject.file_exec_denied,"new actual loader makes no file-backed executable request");
        check(inject.begin_code && inject.begin_rodata && inject.seal_code && inject.seal_rodata,"real helpers handle code and rodata");
        release_loader(loader);
    }
    reset(NONE,0); loader=arena(error,sizeof error);
    if(loader) {
        Fixture f; fixture(&f,"denied",0); SnxU64 address=0x12345678u; inject.all_exec_denied=1;
        check(load_fixture(loader,&f,"denied",&address,error,sizeof error)<0,"policy denying all executable memory still refuses load");
        check(strstr(error,"errno=13")!=NULL,"total execution denial stays visible");
        failed_transaction(loader,address,"denied",0); check(!inject.sync,"denied RX reaches no publication backend");
        inject.all_exec_denied=0; check(!load_fixture(loader,&f,"denied",&address,error,sizeof error),"retry succeeds when RX is permitted");
        if(address!=0x12345678u) check(execute(address)==42,"retry truly executes");
        release_loader(loader);
    } else check(0,"all-execute-denied arena ready");
    reset(NONE,0); loader=arena(error,sizeof error);
    if(loader) {
        Fixture first,later; fixture(&first,"answer",0); fixture(&later,"poisoned",1); SnxU64 ready=0,address=0x12345678u;
        check(!load_fixture(loader,&first,"answer",&ready,error,sizeof error),"poison test first load succeeds");
        if(ready) {
            live_pages(loader); Worker worker; start_worker(&worker,ready); size_t used=snx_code_used(loader);
            inject.point=SYNC; inject.number=EPERM; inject.discard_failure=1;
            check(load_fixture(loader,&later,"poisoned",&address,error,sizeof error)<0 && inject.hit && inject.discard_hit,
                  "publication and rollback failures are both reached");
            failed_transaction(loader,address,"poisoned",used); progress(&worker);
            inject.point=NONE; inject.discard_failure=0; int begins=inject.begin_code+inject.begin_rodata,syncs=inject.sync;
            check(load_fixture(loader,&later,"poisoned",&address,error,sizeof error)<0,"failed rollback disables subsequent loads");
            check(inject.begin_code+inject.begin_rodata==begins && inject.sync==syncs,"disabled loader performs no further mapping or publication");
            failed_transaction(loader,address,"poisoned",used); progress(&worker); stop_worker(&worker);
        }
        release_loader(loader);
    } else check(0,"rollback-failure arena ready");
    reset(NONE,0); loader=arena(error,sizeof error);
    if(loader) {
        size_t capacity=loader->region[SNX_CODE_TEXT].size/inject.page; check(capacity>1 && capacity<100,"capacity fixture is bounded");
        SnxU64 first=0;
        for(size_t i=0;i<capacity;++i) {
            char name[24]; snprintf(name,sizeof name,"page_%zu",i); Fixture f; fixture(&f,name,0); SnxU64 address=0;
            check(!load_fixture(loader,&f,name,&address,error,sizeof error),"each available code page accepts a tiny batch");
            if(!address) break;
            if(!i) first=address;
            check(execute(address)==42,"capacity batch executes"); live_pages(loader);
        }
        Fixture extra; fixture(&extra,"overflow",0); size_t used=snx_code_used(loader); SnxU64 address=0x12345678u;
        check(load_fixture(loader,&extra,"overflow",&address,error,sizeof error)<0,"extra batch is refused before crossing region boundary");
        failed_transaction(loader,address,"overflow",used); if(first) check(execute(first)==42,"capacity refusal preserves old code");
        release_loader(loader);
    } else check(0,"capacity arena ready");
    /* The pack loader measures its runtime and game separately, sums the needs, and loads two batches. A tiny
       runtime followed by a nearly 64 KiB game exposes missing per-batch page padding despite 64 KiB reservations. */
    reset(NONE,0);
    {
        Fixture runtime,game; fixture(&runtime,"answer",0); fixture(&game,"sizedmain",1);
        game.sections[1].sh_size=65000; game.sections[2].sh_size=65000;
        SnxLinkInput runtime_input={.data=(const unsigned char*)&runtime,.size=sizeof runtime,.name="measured runtime"};
        SnxLinkInput game_input={.data=(const unsigned char*)&game,.size=sizeof game,.name="measured main"};
        size_t rt_need[3],game_need[3],combined[3];
        int measured=!snx_code_need(&runtime_input,1,rt_need,error,sizeof error) &&
                     !snx_code_need(&game_input,1,game_need,error,sizeof error);
        check(measured,"runtime and main are each sized by the real production estimator");
        if(measured) {
            for(int k=0;k<3;++k) combined[k]=rt_need[k]+game_need[k];
            loader=snx_code_loader_new_regions(combined,error,sizeof error); inject.loader=loader;
            check(loader!=NULL,"summed runtime/main estimates create the sized arena");
            if(loader) {
                SnxU64 answer=0,main_address=0;
                check(!load_fixture(loader,&runtime,"answer",&answer,error,sizeof error),"sized runtime load succeeds");
                live_pages(loader);
                check(!load_fixture(loader,&game,"sizedmain",&main_address,error,sizeof error),"sized main load succeeds after runtime page sealing");
                if(answer && main_address) {
                    check(execute(answer)==42 && execute(main_address)==49,"sized main relocates its call and read-only data correctly");
                    for(int k=0;k<3;++k)
                        check(loader->region[k].used<=combined[k] && loader->region[k].used<=loader->region[k].size,
                              "summed estimates cover both loads and padding without crossing an arena region");
                    check(loader->region[SNX_CODE_TEXT].used>65536 && loader->region[SNX_CODE_RODATA].used>65536,
                          "fixture actually exercises the 64 KiB reservation boundary that missing padding would exceed");
                }
                live_pages(loader); release_loader(loader);
            }
        }
    }
    reset(NONE,0); loader=arena(error,sizeof error);
    if(loader) {
        Fixture ro; fixture(&ro,"readonly",0);
        ro.sections[1].sh_size=0; ro.sections[3].sh_size=0; ro.symbols[1].st_size=0;
        ro.symbols[3].st_shndx=2; ro.symbols[3].st_info=ELF64_ST_INFO(STB_GLOBAL,STT_OBJECT); ro.symbols[3].st_size=4;
        SnxU64 address=0;
        check(!load_fixture(loader,&ro,"readonly",&address,error,sizeof error),"RODATA-only load succeeds with no code pages");
        if(address) check(*(const uint32_t*)(uintptr_t)address==7,"RODATA-only output is the actual initialized read-only object");
        check(!loader->region[SNX_CODE_TEXT].used && !inject.begin_code && !inject.seal_code && !inject.sync,
              "RODATA-only load requests no executable mapping or instruction publication");
        live_pages(loader); size_t used=snx_code_used(loader); int operations=inject.begin_code+inject.begin_rodata+inject.seal_code+inject.seal_rodata;
        check(!snx_code_load(loader,NULL,0,NULL,0,NULL,error,sizeof error),"empty load is accepted");
        check(snx_code_used(loader)==used && operations==inject.begin_code+inject.begin_rodata+inject.seal_code+inject.seal_rodata && !inject.sync,
              "empty load consumes no space and performs no protection or publication operation");
        release_loader(loader);
    } else check(0,"RODATA-only arena ready");
    alarm(0); printf("%s: %d checks, %d failures; actual host ELF, anonymous W^X, concurrent old code, injected publication; no phone execution\n",
        failures?"FAIL":"PASS",checks,failures); return failures?1:0;
}

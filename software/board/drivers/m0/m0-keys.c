/* SPDX-License-Identifier: MIT */
#include <stdint.h>
#include <stddef.h>
void *memset(void *p,int v,size_t n) { volatile unsigned char *b=p; while(n--) *b++=v; return p; }
#define REG(a) (*(volatile uint32_t *)(a))
struct event { uint32_t seq, code, value, tick; };
struct shared { uint32_t magic, version, tick, raw, stable, head; struct event ev[32]; };
static volatile struct shared *const shm = (void *)0x7000;
extern uint32_t _stack, _bss_start, _bss_end;
void reset(void);
static void fault(void) { for (;;) __asm volatile("wfi"); }
static volatile uint32_t ticks;
void systick(void) { ticks++; }
__attribute__((section(".vectors"),used))
const uintptr_t vectors[16] = {
 (uintptr_t)&_stack, (uintptr_t)reset, (uintptr_t)fault, (uintptr_t)fault,
 0,0,0,0,0,0,0,(uintptr_t)fault,0,0,(uintptr_t)fault,(uintptr_t)systick
};
static void push(uint32_t code,uint32_t value,uint32_t tick) {
 uint32_t h=shm->head; volatile struct event *e=&shm->ev[h&31];
 e->code=code; e->value=value; e->tick=tick;
 __asm volatile("dmb" ::: "memory"); e->seq=h+1;
 __asm volatile("dmb" ::: "memory"); shm->head=h+1;
}
void reset(void) {
 uint32_t *p; uint32_t last=0, stable=0, candidate=0, since[3]={0}, held[3]={0}, next[3]={0};
 const uint32_t codes[3]={139,103,108};
 for(p=&_bss_start;p<&_bss_end;p++) *p=0;
 shm->magic=0; shm->version=1; shm->tick=0; shm->head=0; shm->raw=0; shm->stable=0;
 /* STCLK_M0 is the SDK's 24MHz external SysTick input. */
 REG(0xe000e014)=23999; REG(0xe000e018)=0; REG(0xe000e010)=3;
 __asm volatile("dmb" ::: "memory"); shm->magic=0x4f52424b;
 for (;;) {
  __asm volatile("wfi");
  uint32_t now=ticks; if(now==last) continue; last=now;
  uint32_t raw=(~REG(0xff870070))&7;
  shm->raw=raw; shm->tick=now;
  for(unsigned i=0;i<3;i++) {
   uint32_t bit=1u<<i;
   if((raw^candidate)&bit) { candidate^=bit; since[i]=now; }
   if(((candidate^stable)&bit) && now-since[i]>=20) {
    stable^=bit; held[i]=now; next[i]=500;
    push(codes[i],(stable&bit)?1:0,now);
   }
   if(i && (stable&bit) && now-held[i]>=next[i]) {
    push(codes[i],2,now); next[i]+=100;
   }
  }
  shm->stable=stable;
 }
}

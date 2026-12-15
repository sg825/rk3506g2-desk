// SPDX-License-Identifier: GPL-2.0-only
#include <linux/module.h>
#include <linux/input.h>
#include <linux/firmware.h>
#include <linux/io.h>
#include <linux/gpio.h>
#include <linux/clk.h>
#include <linux/of.h>
#include <linux/of_clk.h>
#include <linux/of_address.h>
#include <asm/unaligned.h>
#include <linux/delay.h>
#include <linux/workqueue.h>
#include <linux/rockchip/rockchip_sip.h>
#include <dt-bindings/clock/rockchip,rk3506-cru.h>

static void __iomem *sram, *cru, *grf, *pmu;
static struct input_dev *keys;
static struct clk *clocks[4];
static unsigned int claimed, enabled, tail;
static bool running;
static unsigned int keycodes[]={KEY_MENU,KEY_UP,KEY_DOWN};
static const unsigned int clockids[]={HCLK_M0,STCLK_M0,ACLK_SYSRAM,HCLK_SYSRAM};
static void poll_keys(struct work_struct *work);
static DECLARE_DELAYED_WORK(poll_work,poll_keys);
static void poll_keys(struct work_struct *work)
{
 void __iomem *sh=sram+0x7000;
 u32 head=readl(sh+20);
 if(head-tail>32) { pr_warn_ratelimited("hw-orb-m0-keys: event overrun\n"); tail=head-32; }
 while(tail!=head) {
  void __iomem *e=sh+24+(tail&31)*16;
  u32 seq=readl(e),code,value;
  if(seq!=tail+1) break;
  code=readl(e+4); value=readl(e+8);
  if((code==KEY_MENU||code==KEY_UP||code==KEY_DOWN)&&value<=2) {
   input_event(keys,EV_KEY,code,value); input_sync(keys);
  }
  tail++;
 }
 if(running) schedule_delayed_work(&poll_work,msecs_to_jiffies(10));
}
static void stop_m0(void)
{
 if(cru) { writel(0x04000400,cru+0xa00); writel(0x04000400,cru+0xa14); readl(cru+0xa14); }
}
static void cleanup(void)
{
 running=false; cancel_delayed_work_sync(&poll_work);
 if(sram) stop_m0();
 if(keys) { input_unregister_device(keys); keys=NULL; }
 while(claimed) gpio_free(32+--claimed);
 while(enabled) clk_disable_unprepare(clocks[--enabled]);
 for(unsigned int i=0;i<ARRAY_SIZE(clocks);i++) if(!IS_ERR_OR_NULL(clocks[i])) clk_put(clocks[i]);
 if(cru) iounmap(cru);
 if(grf) iounmap(grf);
 if(pmu) iounmap(pmu);
 if(sram) iounmap(sram);
}
static int __init orb_init(void)
{
 const struct firmware *fw=NULL; struct device_node *np; struct of_phandle_args a;
 struct resource reserved;
 int ret,i; u32 tick;
 if(!of_machine_is_compatible("hw-orb,rk3506g2-usb-display")) return -ENODEV;
 np=of_find_node_by_path("/reserved-memory/m0-keys@3e00000");
 if(!np) return -ENODEV;
 ret=of_address_to_resource(np,0,&reserved); of_node_put(np);
 if(ret||reserved.start!=0x03e00000||resource_size(&reserved)<0x10000) return -EINVAL;
 ret=request_firmware(&fw,"hw-orb/m0-keys.bin",NULL); if(ret) return ret;
 if(fw->size<64 || fw->size>0x6000) { release_firmware(fw); return -EINVAL; }
 np=of_find_compatible_node(NULL,NULL,"rockchip,rk3506-cru");
 if(!np) { release_firmware(fw); return -ENODEV; }
 a.np=np; a.args_count=1;
 for(i=0;i<ARRAY_SIZE(clocks);i++) {
  a.args[0]=clockids[i]; clocks[i]=of_clk_get_from_provider(&a);
  if(IS_ERR(clocks[i])) { ret=PTR_ERR(clocks[i]); goto fail_node; }
  ret=clk_prepare_enable(clocks[i]); if(ret) goto fail_node; enabled++;
 }
 of_node_put(np); np=NULL;
 for(i=0;i<3;i++) {
  ret=gpio_request(32+i,"hw-orb-m0-key"); if(ret) goto fail; claimed++;
  ret=gpio_direction_input(32+i); if(ret) goto fail;
 }
 sram=ioremap(0x03e00000,0x8000); cru=ioremap(0xff9a0000,0x1000);
 grf=ioremap(0xff288000,0x1000); pmu=ioremap(0xff900000,0x1000);
 if(!sram||!cru||!grf||!pmu) { ret=-ENOMEM; goto fail; }
 stop_m0();
 /* Use explicit word transactions for the shared firmware/control region. */
 for(i=0;i<0x8000;i+=4) writel(0,sram+i);
 for(i=0;i<fw->size;i+=4) {
  u8 word[4]={0}; memcpy(word,fw->data+i,min_t(size_t,4,fw->size-i));
  writel(get_unaligned_le32(word),sram+i);
 }
 wmb();
 pr_info("hw-orb-m0-keys: SRAM copied vector=%08x/%08x bytes=%zu\n",readl(sram),readl(sram+4),fw->size);
 release_firmware(fw); fw=NULL;
 /* Same secure code-address mapping used by the RK3506 U-Boot MCU loader. */
 ret=sip_smc_mcu_config(RK_SIP_CFG_BUSMCU_0_ID,CONFIG_MCU_CODE_START_ADDR,0x03e00000);
 if(ret) { pr_err("hw-orb-m0-keys: mapping SMC returned %d\n",ret); goto fail; }
 pr_info("hw-orb-m0-keys: mapped vector=%08x/%08x\n",readl(sram),readl(sram+4));
 writel(0x0bcd3d80,grf+0x90);
 writel(0x00060004,pmu+0x0c);
 writel(0x0c000000,cru+0x814);
 /* Deassert only the M0 bus reset. */
 writel(0x04000000,cru+0xa00);
 writel(0x04000000,cru+0xa14); readl(cru+0xa14);
 for(i=0;i<100;i++) { if(readl(sram+0x7000)==0x4f52424b) break; msleep(10); }
 if(i==100) { pr_err("hw-orb-m0-keys: no MCU heartbeat; gate5=%08x reset0=%08x reset5=%08x vector=%08x/%08x shared=%08x\n",readl(cru+0x814),readl(cru+0xa00),readl(cru+0xa14),readl(sram),readl(sram+4),readl(sram+0x7000)); ret=-ETIMEDOUT; goto fail; }
 tick=readl(sram+0x7008); msleep(30);
 if(readl(sram+0x7008)==tick) { pr_err("hw-orb-m0-keys: SysTick did not advance\n"); ret=-ETIMEDOUT; goto fail; }
 keys=input_allocate_device(); if(!keys) { ret=-ENOMEM; goto fail; }
 keys->name="HW Orb M0 Buttons"; keys->phys="hw-orb/m0-sram"; keys->id.bustype=BUS_HOST;
 for(i=0;i<3;i++) input_set_capability(keys,EV_KEY,keycodes[i]);
 ret=input_register_device(keys); if(ret) { input_free_device(keys);keys=NULL;goto fail; }
 tail=readl(sram+0x7014); running=true;
 schedule_delayed_work(&poll_work,msecs_to_jiffies(10));
 pr_info("hw-orb-m0-keys: M0 running, debounce20ms, GPIO1_A0/A1/A2; tick=%u\n",readl(sram+0x7008));
 return 0;
fail_node:
 of_node_put(np);
fail:
 if(fw) release_firmware(fw);
 cleanup(); return ret;
}
static void __exit orb_exit(void) { cleanup(); }
module_init(orb_init); module_exit(orb_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("HW Orb M0 debounced three-button input bridge");
MODULE_FIRMWARE("hw-orb/m0-keys.bin");

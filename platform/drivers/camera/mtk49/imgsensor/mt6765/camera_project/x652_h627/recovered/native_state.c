// SPDX-License-Identifier: GPL-2.0
/* Native storage and lock ownership for the recovered X652 camera slices. */
#include <linux/spinlock.h>
#include <linux/export.h>
#include "samsung_timing.h"
#include "main2_lifecycle.h"
#include "gc5035_state.h"
struct x652_gc5035_timing x652_gc5035_timing;
u16 x652_gc5035_current_fps;
u8 x652_gc5035_address_selector;
u32 x652_gc5035_gain_ratio = 256; /* ELF word at 0xffffff80097ca1e0 */
u8 x652_gc5035_otp_state[58];
u16 x652_otp_word_at_1851, x652_otp_word_at_1853;
/* X652 6.12: cam_cal (x652_sensorotp.c) is its own module, x652-camcal.ko */
EXPORT_SYMBOL_GPL(x652_otp_word_at_1851);
EXPORT_SYMBOL_GPL(x652_otp_word_at_1853);
static DEFINE_SPINLOCK(gc5035_lock);
void x652_gc5035_lock(void) { spin_lock(&gc5035_lock); }
void x652_gc5035_unlock(void) { spin_unlock(&gc5035_lock); }
unsigned long x652_gc5035_lock_irqsave(void)
{
	unsigned long flags;
	spin_lock_irqsave(&gc5035_lock, flags);
	return flags;
}
void x652_gc5035_unlock_irqrestore(unsigned long flags)
{
	spin_unlock_irqrestore(&gc5035_lock, flags);
}
struct x652_samsung_timing x652_s5k3p9sx_timing, x652_s5kgd1_timing;
struct x652_main2_state x652_sp250a_state, x652_ov2685_state;
u8 x652_s5k3p9sx_mode, x652_s5k3p9sx_address_selector;
u32 x652_s5kgd1_open_word;
u16 x652_sp250a_current_fps, x652_ov2685_current_fps;
u32 x652_s5k3p9sx_shutter_request = 0x200; /* ELF 0xffffff80097c9f80 */
u32 x652_s5kgd1_shutter_request = 0x3d0; /* ELF 0xffffff80097ca018 */
u32 x652_sp250a_shutter_request = 0x46e; /* ELF 0xffffff80097ca0b0 */
static DEFINE_SPINLOCK(s5k3p9sx_lock);
void x652_s5k3p9sx_lock(void) { spin_lock(&s5k3p9sx_lock); }
void x652_s5k3p9sx_unlock(void) { spin_unlock(&s5k3p9sx_lock); }
unsigned long x652_s5k3p9sx_lock_irqsave(void)
{
	unsigned long flags;
	spin_lock_irqsave(&s5k3p9sx_lock, flags);
	return flags;
}
void x652_s5k3p9sx_unlock_irqrestore(unsigned long flags)
{
	spin_unlock_irqrestore(&s5k3p9sx_lock, flags);
}
static DEFINE_SPINLOCK(s5kgd1_lock);
void x652_s5kgd1_lock(void) { spin_lock(&s5kgd1_lock); }
void x652_s5kgd1_unlock(void) { spin_unlock(&s5kgd1_lock); }
unsigned long x652_s5kgd1_lock_irqsave(void)
{
	unsigned long flags;
	spin_lock_irqsave(&s5kgd1_lock, flags);
	return flags;
}
void x652_s5kgd1_unlock_irqrestore(unsigned long flags)
{
	spin_unlock_irqrestore(&s5kgd1_lock, flags);
}
static DEFINE_SPINLOCK(sp250a_lock);
void x652_sp250a_lock(void) { spin_lock(&sp250a_lock); }
void x652_sp250a_unlock(void) { spin_unlock(&sp250a_lock); }
unsigned long x652_sp250a_lock_irqsave(void)
{
	unsigned long flags;
	spin_lock_irqsave(&sp250a_lock, flags);
	return flags;
}
void x652_sp250a_unlock_irqrestore(unsigned long flags)
{
	spin_unlock_irqrestore(&sp250a_lock, flags);
}
static DEFINE_SPINLOCK(ov2685_lock);
void x652_ov2685_lock(void) { spin_lock(&ov2685_lock); }
void x652_ov2685_unlock(void) { spin_unlock(&ov2685_lock); }
unsigned long x652_ov2685_lock_irqsave(void)
{
	unsigned long flags;
	spin_lock_irqsave(&ov2685_lock, flags);
	return flags;
}
void x652_ov2685_unlock_irqrestore(unsigned long flags)
{
	spin_unlock_irqrestore(&ov2685_lock, flags);
}

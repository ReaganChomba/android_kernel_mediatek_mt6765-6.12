// SPDX-License-Identifier: GPL-2.0
/*
 * X652 audio stage 1, read only. Binds no device, enables no clock, writes no register,
 * requests no GPIO. Idle at load (the PMIC wrapper and clock modules may not be up yet):
 * writing 1 to /sys/module/x652_audio_probe/parameters/run (the smoke test does it after
 * its first report) logs:
 *  - the MT6357 audio ID registers through the pwrap regmap (the regmap the donor codec
 *    uses: mtk-soc-codec-6357.c:6063-6080 takes the parent mt6397 regmap);
 *  - DCXO_CW14 (XO_AUDIO_EN_M is bit 13 per donor mtk-soc-codec-6357.c:282-311);
 *  - that each of the 18 AFE clocks named in the DL1 node resolves (clk_get, no enable);
 *  - the extamp GPIO property (IRQ routing is already checked by the board DT gate).
 * No AFE MMIO read: with CLK_AUDIO_AFE/CLK_IFR_AUDIO gated, an access could stall the bus.
 *
 * Register addresses:
 *   AUD_TOP_ID   0x2080  V49 codec/mt6357/mtk-auddrv-ana.h:68-69
 *   AUDIO_DIG_ID 0x1580  V49 codec/mt6357/mtk-auddrv-ana.h:128
 *   DCXO_CW14    0x07ac  donor include/linux/mfd/mt6357/registers.h:325
 * Expected values of the ID registers are NOT known from a cited source: log only.
 */
#include <linux/clk.h>
#include <linux/kstrtox.h>
#include <linux/mutex.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>

static const char *const afe_clks[] = {	/* donor mt6765.dts:3355-3372 = stock clock-names */
	"aud_afe_clk", "aud_dac_clk", "aud_dac_predis_clk", "aud_adc_clk", "aud_apll22m_clk",
	"aud_apll1_tuner_clk", "aud_tml_clk", "aud_infra_clk", "mtkaif_26m_clk", "top_mux_audio",
	"top_mux_audio_int", "top_sys_pll1_d4", "top_mux_aud_1", "top_apll1_ck", "top_mux_aud_eng1",
	"top_apll1_d8", "apmixed_apll1", "top_clk26m_clk",
};

static const struct { const char *name; unsigned int reg; } pmic_regs[] = {
	{ "AUD_TOP_ID", 0x2080 }, { "AUDIO_DIG_ID", 0x1580 }, { "DCXO_CW14", 0x07ac },
};

static void x652_audio_pmic(void)
{
	struct device_node *codec, *pmic, *pwrap;
	struct platform_device *pdev;
	struct regmap *map;
	unsigned int i, val = 0;

	/* pmic_codec -> main_pmic -> pwrap */
	codec = of_find_compatible_node(NULL, NULL, "mediatek,mt6357-sound");
	pmic = codec ? of_get_parent(codec) : NULL;
	of_node_put(codec);
	pwrap = pmic ? of_get_parent(pmic) : NULL;
	of_node_put(pmic);
	pdev = pwrap ? of_find_device_by_node(pwrap) : NULL;
	of_node_put(pwrap);
	map = pdev ? dev_get_regmap(&pdev->dev, NULL) : NULL;
	if (!map) {
		pr_err("x652-audio: pwrap regmap unavailable\n");
		goto out;
	}
	for (i = 0; i < ARRAY_SIZE(pmic_regs); i++) {
		int ret = regmap_read(map, pmic_regs[i].reg, &val);

		if (ret)
			val = 0;
		pr_info("x652-audio: pmic %s 0x%04x = %s0x%04x (%d)\n", pmic_regs[i].name,
			pmic_regs[i].reg, ret ? "error " : "", val, ret);
	}
	pr_info("x652-audio: XO_AUDIO_EN_M %u\n", (val >> 13) & 1);	/* val = DCXO_CW14, last read */
out:
	if (pdev)
		put_device(&pdev->dev);
}

static void x652_audio_afe(void)
{
	struct device_node *np = of_find_compatible_node(NULL, NULL, "mediatek,mt_soc_pcm_dl1");
	unsigned int i, ok = 0;
	u32 gpio[3];

	if (!np) {
		pr_err("x652-audio: no mt_soc_pcm_dl1 node\n");
		return;
	}
	for (i = 0; i < ARRAY_SIZE(afe_clks); i++) {
		struct clk *clk = of_clk_get_by_name(np, afe_clks[i]);

		if (IS_ERR(clk)) {
			pr_err("x652-audio: clock %s: %ld\n", afe_clks[i], PTR_ERR(clk));
			continue;
		}
		pr_info("x652-audio: clock %s rate %lu\n", afe_clks[i], clk_get_rate(clk));
		clk_put(clk);
		ok++;
	}
	/* No irq_of_parse_and_map(): mapping sets the trigger type, i.e. writes sysirq. */
	pr_info("x652-audio: afe clocks %u/%zu\n", ok, ARRAY_SIZE(afe_clks));
	if (!of_property_read_u32_array(np, "extamp_gpio", gpio, 3))
		pr_info("x652-audio: extamp_gpio pin %u flags %u (not requested)\n", gpio[1], gpio[2]);
	of_node_put(np);
}

static DEFINE_MUTEX(x652_audio_lock);

static int run_set(const char *val, const struct kernel_param *kp)
{
	bool go;
	int ret = kstrtobool(val, &go);

	if (ret || !go)
		return ret;
	mutex_lock(&x652_audio_lock);
	x652_audio_pmic();
	x652_audio_afe();
	mutex_unlock(&x652_audio_lock);
	return 0;
}

static const struct kernel_param_ops run_ops = { .set = run_set };
module_param_cb(run, &run_ops, NULL, 0200);
MODULE_PARM_DESC(run, "Write 1 to log the MT6357 audio IDs and the AFE clocks (read only)");

static int __init x652_audio_probe_init(void)
{
	pr_info("x652-audio: ready; write 1 to /sys/module/x652_audio_probe/parameters/run\n");
	return 0;
}
module_init(x652_audio_probe_init);

static void __exit x652_audio_probe_exit(void)
{
}
module_exit(x652_audio_probe_exit);

MODULE_DESCRIPTION("X652 audio stage 1: read-only AFE/MT6357 evidence");
MODULE_LICENSE("GPL");

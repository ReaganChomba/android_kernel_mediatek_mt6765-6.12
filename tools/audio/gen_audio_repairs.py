"""Generator: X652 stage-1 audio source_repairs for manifests/platform.json.

Run with python -I.  Input is the pinned donor tree (or the flattened copies under
research/audio/donor_src).  It emits source_repairs whose sha256 values chain per file
in list order, exactly as tools/provider_gate.apply() -> ci.repair_framework_source()
applies them (sha of the LF text before each repair, `before` must occur
expected_count times).

Usage:
  python -I tools/audio/gen_audio_repairs.py --donor <pinned kernel_device_modules-6.12> > repairs.json
  (a sparse checkout is read with git show HEAD:)
"""
import argparse
import hashlib
import json
import re
import subprocess
import sys
from pathlib import Path

DM = "kernel_device_modules-6.12/"
CI = "sound/soc/mediatek/common_int/"
CODEC = "sound/soc/mediatek/codec/mtk-soc-codec-6357.c"
GPIO_C = CI + "mtk-auddrv-gpio.c"
GPIO_H = CI + "mtk-auddrv-gpio.h"

# Stage-1 modules: the mt6765 legacy set of kernel/kleaf/mgk_64.bzl:4143,4146-4173,
# composed as in common_int/Makefile (mtk-soc-sound, mtk-soc-sound-cycle-dependent).
STAGE1_COMMON_INT = """mtk-soc-afe-control mtk-soc-pcm-dl1-i2s0 mtk-soc-pcm-dl2 mtk-soc-pcm-voice-md2-bt
mtk-soc-pcm-voice-md2 mtk-soc-pcm-voice-md1 mtk-soc-pcm-voice-md1-bt mtk-soc-pcm-voice-usb mtk-auddrv-afe
mtk-soc-pcm-common mtk-soc-pcm-dummy mtk-auddrv-gpio mtk-soc-speaker-amp mtk-soc-pcm-capture mtk-soc-pcm-dl1
mtk-soc-pcm-routing mtk-soc-pcm-capture2 mtk-soc-pcm-i2s2-adc2 mtk-soc-pcm-voice-usb-echoref
mtk-soc-pcm-dl1-i2s0Dl1 mtk-soc-pcm-i2s0-awb mtk-soc-pcm-uldlloopback mtk-soc-pcm-deep-buffer-dl
mtk-soc-pcm-mrgrx mtk-soc-pcm-mrgrx-awb mtk-soc-pcm-fm-i2s mtk-soc-pcm-fm-i2s-awb mtk-soc-pcm-dl1-awb
mtk-soc-pcm-dl1-bt mtk-soc-pcm-bt-dai mtk-soc-dai-stub mtk-soc-dai-routing mtk-soc-codec-dummy
mtk-soc-pcm-fmtx mtk-soc-tdm-capture mtk-soc-pcm-hp-impedance mtk-soc-machine""".split()

EVID_CFI = ("ACK f9211ef4 include/linux/platform_device.h:252-255 (void remove), "
            "include/sound/soc-component.h:79 (void remove), :140-143 (copy takes struct iov_iter *); "
            "scripts/Makefile.extrawarn:95 -Werror=incompatible-pointer-types; resolved config "
            "CONFIG_CFI_CLANG=y, CFI_PERMISSIVE not set")


class Tree:
    def __init__(self, donor=None, flat=None):
        self.donor, self.flat, self.text = donor, flat, {}

    def path(self, rel):
        if self.donor:
            return self.donor / rel
        name = rel.replace("sound/soc/mediatek/", "", 1).replace("/", "_")
        p = self.flat / "all" / name
        return p if p.exists() else self.flat / ("sound_soc_mediatek_" + name)

    def get(self, rel):
        if rel not in self.text:
            path = self.path(rel)
            if self.donor and not path.exists():   # sparse checkout: read the pinned blob
                out = subprocess.run(["git", "-C", str(self.donor), "show", "HEAD:./" + rel],
                                     capture_output=True, check=True)
                self.text[rel] = out.stdout.decode("utf-8").replace("\r\n", "\n")
            else:
                self.text[rel] = path.read_text(encoding="utf-8").replace("\r\n", "\n")
        return self.text[rel]


def sha(text):
    return hashlib.sha256(text.encode()).hexdigest()


def repair(tree, out, rel, before, after, reason, evidence, count=1):
    text = tree.get(rel)
    if text.count(before) != count:
        raise SystemExit("anchor count %d != %d in %s: %r" % (text.count(before), count, rel, before[:80]))
    out.append({"path": DM + rel, "source_text_sha256_lf": sha(text), "before": before, "after": after,
                **({"expected_count": count} if count != 1 else {}), "reason": reason, "evidence": evidence})
    tree.text[rel] = text.replace(before, after)


def struct_block(text, member, fn, kinds):
    """Text from the opening line of the struct that sets `.member = fn,` up to and including that line."""
    m = re.search(r"\n\t*\.%s\s*=\s*%s,\n" % (member, fn), text)
    if not m:
        return None
    start = max(text.rfind("\n" + k, 0, m.start()) for k in kinds)
    if start < 0:
        raise SystemExit("no struct for %s" % fn)
    return text[start + 1:m.end()]


def wrap_remove(tree, out, rel):
    text = tree.get(rel)
    for member_kind, arg, kinds in (
            ("platform_device", "pdev", ["static struct platform_driver ", "static const struct platform_driver "]),
            ("i2c_client", "client", ["static struct i2c_driver "]),
            ("snd_soc_component", "component", ["static const struct snd_soc_component_driver ",
                                                "static struct snd_soc_component_driver "])):
        for fn in re.findall(r"\n\t*\.remove\s*=\s*(\w+),", text):
            if not re.search(r"\nstatic int %s\(struct %s \*\w+\)\n\{" % (fn, member_kind), text):
                continue
            block = struct_block(text, "remove", fn, kinds)
            if block is None or not block.startswith(tuple(kinds)):
                continue
            wrapper = ("/* X652: 6.12 .remove returns void; keep the vendor body, drop its int. */\n"
                       "static void x652_%s(struct %s *%s)\n{\n\t%s(%s);\n}\n\n" % (fn, member_kind, arg, fn, arg))
            new = wrapper + re.sub(r"\.remove(\s*)=(\s*)%s," % fn, r".remove\1=\2x652_%s," % fn, block, count=1)
            repair(tree, out, rel, block, new,
                   "Type the %s remove callback as 6.12 expects; without this kCFI traps on unbind/cleanup "
                   "and the DDK build fails with -Werror=incompatible-pointer-types." % fn, EVID_CFI)
            text = tree.get(rel)


def wrap_copy(tree, out, rel):
    text = tree.get(rel)
    for fn in re.findall(r"\n\t*\.copy\s*=\s*(\w+),", text):
        d = re.search(r"\n(?:static\s+)?int\s+%s\s*\(([^)]*)\)\s*\{" % fn, text)
        if not d or "iov_iter" in d.group(1) or "__user" not in d.group(1):
            continue
        block = struct_block(text, "copy", fn, ["static const struct snd_soc_component_driver ",
                                                 "static struct snd_soc_component_driver "])
        wrapper = (
            "/* X652: 6.12 ALSA passes an iov_iter (sound/core/pcm_lib.c do_transfer: import_ubuf for\n"
            " * user buffers, kvec only for in-kernel callers). Hand the vendor copy its user pointer. */\n"
            "static int x652_%s(struct snd_soc_component *component,\n"
            "\t\tstruct snd_pcm_substream *substream, int channel,\n"
            "\t\tunsigned long pos, struct iov_iter *iter, unsigned long bytes)\n{\n"
            "\tif (!iter_is_ubuf(iter))\n\t\treturn -EFAULT;\n"
            "\treturn %s(component, substream, channel, pos,\n\t\t\titer_iov_addr(iter), bytes);\n}\n\n" % (fn, fn))
        new = wrapper + re.sub(r"\.copy(\s*)=(\s*)%s," % fn, r".copy\1=\2x652_%s," % fn, block, count=1)
        repair(tree, out, rel, block, new,
               "Adapt the pre-6.5 __user copy callback %s to the 6.12 iov_iter signature. Unrepaired it is a "
               "kCFI trap on the first write and would treat the iov_iter address as a user pointer." % fn,
               EVID_CFI + "; ACK include/linux/uio.h:92,108; sound/core/pcm_lib.c:2099-2122")
        text = tree.get(rel)


EXTAMP_C = r'''static DEFINE_MUTEX(gpio_request_mutex);

/* X652: stock AudDrv_GPIO_probe / Tran_AudDrv_GPIO_EXTAMP_Sel (V49 commit 0b5599c2b,
 * sound/soc/mediatek/common_int/mtk-auddrv-gpio.c:158-212), not the donor's pinctrl
 * three-pulse path. Board values: extamp_gpio = <&pio 151 0>, extamp_mode = 1,
 * extamp_speech_mode = 1 (board/x652/x652-h627.dtso fragment@17). */
static int x652_extamp_gpio = -ENODEV;
static u32 x652_extamp_mode, x652_extamp_speech_mode;

static void x652_extamp_probe(struct device *dev)
{
	int gpio, ret;

	gpio = of_get_named_gpio(dev->of_node, "extamp_gpio", 0);
	if (!gpio_is_valid(gpio)) {
		dev_err(dev, "X652 extamp GPIO unavailable: %d\n", gpio);
		return;
	}
	if (of_property_read_u32(dev->of_node, "extamp_mode", &x652_extamp_mode) ||
	    of_property_read_u32(dev->of_node, "extamp_speech_mode",
				 &x652_extamp_speech_mode)) {
		dev_err(dev, "X652 extamp modes absent\n");
		return;
	}
	ret = devm_gpio_request_one(dev, gpio, GPIOF_OUT_INIT_LOW, "extamp_gpio");
	if (ret) {
		dev_err(dev, "X652 extamp GPIO request: %d\n", ret);
		return;
	}
	/* Stock uses non-sleeping raw GPIO writes and 1us edges. */
	if (gpiod_cansleep(gpio_to_desc(gpio))) {
		dev_err(dev, "X652 extamp requires non-sleeping GPIO\n");
		return;
	}
	x652_extamp_gpio = gpio;
	dev_info(dev, "X652 extamp gpio %d mode %u speech %u\n", gpio,
		 x652_extamp_mode, x652_extamp_speech_mode);
}

int x652_audio_extamp_select(bool enable, bool speech)
{
	u32 i, mode = speech ? x652_extamp_speech_mode : x652_extamp_mode;

	if (!gpio_is_valid(x652_extamp_gpio))
		return -ENODEV;
	mutex_lock(&gpio_request_mutex);
	if (enable) {
		for (i = 0; i < mode; i++) {
			gpio_set_value(x652_extamp_gpio, 0);
			udelay(1);
			gpio_set_value(x652_extamp_gpio, 1);
			udelay(1);
		}
	} else {
		gpio_set_value(x652_extamp_gpio, 0);
	}
	mutex_unlock(&gpio_request_mutex);
	return 0;
}
EXPORT_SYMBOL_GPL(x652_audio_extamp_select);
'''

EXT_SPK_BEFORE = '''	if (enable) {
		AudDrv_GPIO_EXTAMP_Select(false, 3);
		/*udelay(1000); */
		usleep_range(1 * 1000, 2 * 1000);
		AudDrv_GPIO_EXTAMP_Select(true, 3);
		usleep_range(5 * 1000, 10 * 1000);
	} else {
		AudDrv_GPIO_EXTAMP_Select(false, 3);
		udelay(500);
	}
}
'''
EXT_SPK_AFTER = '''	/* X652: stock Ext_Speaker_Amp_Set, raw board GPIO pulses, 40ms on / 500us off
	 * (V49 0b5599c2b codec/mt6357/mtk-soc-codec-6357.c:3462-3474). */
	if (x652_audio_extamp_select(enable, false)) {
		pr_err("X652 external speaker GPIO unavailable\\n");
		return;
	}
	if (enable)
		msleep(40);
	else
		udelay(500);
}
'''


def main():
    ap = argparse.ArgumentParser()
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument("--donor", type=Path)
    g.add_argument("--flat", type=Path)
    a = ap.parse_args()
    tree, out = Tree(a.donor, a.flat), []
    V49 = "V49 0b5599c2b"

    repair(tree, out, GPIO_C, "#include <linux/gpio.h>\n",
           "#include <linux/device.h>\n#include <linux/gpio.h>\n#include <linux/of_gpio.h>\n",
           "dev_err()/struct device and of_get_named_gpio() for the X652 extamp GPIO; none of the "
           "vendor includes pulls in linux/device.h on 6.12.",
           "ACK f9211ef4 include/linux/of_gpio.h:22, include/linux/dev_printk.h:153; CI 51617452927 "
           "mtk-auddrv-gpio.c:159-181 undeclared dev_err, incomplete struct device")
    repair(tree, out, GPIO_C, "static DEFINE_MUTEX(gpio_request_mutex);\n", EXTAMP_C,
           "X652 speaker amplifier enable is one raw GPIO151 pulse (mode 1), not the donor 3-pulse pinctrl "
           "path; the donor's extamp pinctrl states are unreachable (pinctrl-8/9 absent).",
           V49 + " common_int/mtk-auddrv-gpio.c:158-212; Documentation/x652-peripherals.md:67-86; "
           "board/x652/x652-h627.dtso:503-518")
    repair(tree, out, GPIO_C, "\tpinctrlaud = devm_pinctrl_get(dev);\n",
           "\tx652_extamp_probe(dev);\n\tpinctrlaud = devm_pinctrl_get(dev);\n",
           "Request the extamp GPIO low at AFE probe, as stock does first in AudDrv_GPIO_probe.",
           V49 + " common_int/mtk-auddrv-gpio.c:222-224")
    repair(tree, out, GPIO_H, "int AudDrv_GPIO_EXTAMP_Select(int bEnable, int mode);\n",
           "int AudDrv_GPIO_EXTAMP_Select(int bEnable, int mode);\nint x652_audio_extamp_select(bool enable, bool speech);\n",
           "Prototype for the codec module.", V49 + " common_int/mtk-auddrv-gpio.h:78")
    repair(tree, out, CODEC, EXT_SPK_BEFORE, EXT_SPK_AFTER,
           "X652 Ext_Speaker_Amp_Change: stock timing and pulse count.",
           V49 + " codec/mt6357/mtk-soc-codec-6357.c:3462-3474; Documentation/x652-peripherals.md:67-86")
    for rel in (CODEC, CI + "mtk-soc-machine.c"):
        text = tree.get(rel)
        for h in ("mt6357.h", "mt6357-accdet.h"):
            inc = '#include "../../codecs/%s"\n' % h
            if inc in text:
                repair(tree, out, rel, inc, '#include "%s"\n' % h,
                       "Flat x652 package: the codecs header is copied next to the source.",
                       "additions copy list; sound/soc/codecs/BUILD.bazel:112-126 does not export mt6357.h")
    repair(tree, out, CI + "mtk-soc-pcm-routing.c", "#if IS_ENABLED(CONFIG_DEVICE_MODULES_DRM_MEDIATEK)\n",
           "#if 0 /* X652: no mediatek-drm (x652-display instead); no mtk_disp_notifier provider */\n",
           "Drop the display blank notifier; it would pull mediatek-drm into the closure.",
           "donor common_int/mtk-soc-pcm-routing.c:65-67,1052-1076,1100-1106; resolved config "
           "CONFIG_DEVICE_MODULES_DRM_MEDIATEK=m", count=3)
    repair(tree, out, CI + "mtk-soc-afe-control.c", "#if IS_ENABLED(CONFIG_MTK_SPM_V0)\n",
           "#if 0 /* X652: no SPM v0 module in the X652 closure */\n",
           "RegisterConditionEnterSuspend comes from SPM v0, which the X652 closure does not load; the "
           "recovery smoke test does not suspend.",
           "donor common_int/mtk-soc-afe-control.c:56-58,4853-4855; resolved config CONFIG_MTK_SPM_V0=m",
           count=2)
    repair(tree, out, CI + "mtk-soc-pcm-dummy.c",
           "static int mtk_pcm_prepare(struct snd_pcm_substream *substream)\n",
           "static int mtk_pcm_prepare(struct snd_soc_component *component,\n"
           "\t\t\t   struct snd_pcm_substream *substream)\n",
           "The component .prepare callback takes the component first in 6.12; the vendor body ignores "
           "both arguments. Without this kCFI traps on prepare and -Werror=incompatible-pointer-types "
           "fails the DDK build.",
           "ACK f9211ef4 include/sound/soc-component.h (struct snd_soc_component_driver.prepare); "
           "donor common_int/mtk-soc-pcm-dummy.c:126,166")
    for m in STAGE1_COMMON_INT:
        rel = CI + m + ".c"
        wrap_copy(tree, out, rel)
        wrap_remove(tree, out, rel)
    json.dump(out, sys.stdout, indent=2)
    sys.stdout.write("\n")
    print("repairs: %d over %d files" % (len(out), len({r["path"] for r in out})), file=sys.stderr)


if __name__ == "__main__":
    main()

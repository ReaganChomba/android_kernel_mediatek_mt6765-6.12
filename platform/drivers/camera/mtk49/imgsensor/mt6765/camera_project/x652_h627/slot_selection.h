/* Stock CUSTOM_TRAN selections are active board policy, not inert metadata. */
#ifndef X652_SLOT_SELECTION_H
#define X652_SLOT_SELECTION_H
#include <linux/kernel.h>
#include <linux/string.h>
static inline bool x652_camera_sensor_allowed(unsigned int slot,
					      const char *name)
{
	static const char * const selections[] = {
		CONFIG_CUSTOM_TRAN_KERNEL_MAIN_IMGSENSOR,
		CONFIG_CUSTOM_TRAN_KERNEL_SUB_IMGSENSOR,
		CONFIG_CUSTOM_TRAN_KERNEL_MAIN2_IMGSENSOR,
		CONFIG_CUSTOM_TRAN_KERNEL_MAIN3_IMGSENSOR,
		CONFIG_CUSTOM_TRAN_KERNEL_MAIN4_IMGSENSOR,
	};
	const char *match, *start;
	size_t len;

	if (slot >= ARRAY_SIZE(selections) || !name)
		return false;
	len = strlen(name);
	if (!len)
		return false;
	start = selections[slot];
	for (match = strstr(start, name); match;
	     match = strstr(match + 1, name))
		if ((match == start || match[-1] == ' ') &&
		    (!match[len] || match[len] == ' '))
			return true;
	return false;
}
#endif

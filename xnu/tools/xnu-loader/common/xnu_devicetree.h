/*
 * Builder for the device tree the XNU platform expert expects.
 *
 * The kernel does not read a flattened device tree. pexpert/gen/device_tree.c
 * walks a node list:
 *
 *	struct DeviceTreeNode { uint32_t nProperties; uint32_t nChildren; }
 *	struct DeviceTreeNodeProperty { char name[32]; uint32_t length; }
 *
 * The properties follow the node header, the children follow the
 * properties and a property value is padded to a four byte boundary. The
 * name of a node is its "name" property.
 */

#ifndef _XNU_LOADER_DEVICETREE_H_
#define _XNU_LOADER_DEVICETREE_H_

#include <stdint.h>
#include <stddef.h>

#define XNU_DT_NAME_LEN	32

struct xnu_dt_writer {
	char *next;
	char *end;
};

static inline uint32_t xnu_dt_strlen(const char *s)
{
	uint32_t n = 0;

	while (s[n])
		n++;
	return n;
}

static inline void xnu_dt_node(struct xnu_dt_writer *w, uint32_t nprops,
			       uint32_t nchildren)
{
	uint32_t *node = (uint32_t *)(uintptr_t)w->next;

	node[0] = nprops;
	node[1] = nchildren;
	w->next += 8;
}

static inline void xnu_dt_prop(struct xnu_dt_writer *w, const char *name,
			       const void *value, uint32_t length)
{
	char *p = w->next;
	uint32_t nlen = xnu_dt_strlen(name);

	for (uint32_t i = 0; i < XNU_DT_NAME_LEN; i++)
		p[i] = 0;
	for (uint32_t i = 0; i < nlen && i < XNU_DT_NAME_LEN - 1; i++)
		p[i] = name[i];
	*(uint32_t *)(uintptr_t)(p + XNU_DT_NAME_LEN) = length;
	w->next = p + XNU_DT_NAME_LEN + 4;

	if (length) {
		const char *s = (const char *)value;

		for (uint32_t i = 0; i < length; i++)
			w->next[i] = s[i];
		w->next += length;
	}
	while (((uintptr_t)w->next & 3) && w->next < w->end)
		*w->next++ = 0;
}

static inline void xnu_dt_prop_str(struct xnu_dt_writer *w, const char *name,
				   const char *value)
{
	xnu_dt_prop(w, name, value, xnu_dt_strlen(value) + 1);
}

static inline void xnu_dt_prop_u32(struct xnu_dt_writer *w, const char *name,
				   uint32_t value)
{
	xnu_dt_prop(w, name, &value, sizeof(value));
}

/*
 * Build the node list for the Lumia 640. The kernel reads /chosen for the
 * firmware version, the debug flag and the root device, and passes the
 * tree on to IOKit.
 */
static inline uint32_t xnu_dt_build(char *buffer, uint32_t buffer_size,
				    uint32_t mem_base, uint32_t mem_size,
				    const char *cmdline)
{
	struct xnu_dt_writer w;
	uint32_t reg[2];

	w.next = buffer;
	w.end = buffer + buffer_size;

	/*
	 * The root node carries the identity of the board.  IOKit matches the
	 * platform expert driver against these properties: without a
	 * compatible the platform nub matches nothing and IOPanicPlatform
	 * takes the kernel down with "Unable to find driver for this
	 * platform".
	 */
	xnu_dt_node(&w, 3, 3);
	xnu_dt_prop_str(&w, "name", "/");
	xnu_dt_prop_str(&w, "compatible", "microsoft,dempsey");
	xnu_dt_prop_str(&w, "model", "Microsoft Lumia 640");

	/* /chosen: five properties, always the same ones, so that the
	 * property count in the node header stays correct. */
	xnu_dt_node(&w, 5, 0);
	xnu_dt_prop_str(&w, "name", "chosen");
	xnu_dt_prop_str(&w, "firmware-version", "lk2nd-xnu");
	xnu_dt_prop_u32(&w, "debug-enabled", 1);
	xnu_dt_prop_str(&w, "root-device", "sd0a");
	xnu_dt_prop_str(&w, "bootargs", (cmdline && cmdline[0]) ? cmdline : "");

	/* /memory */
	xnu_dt_node(&w, 2, 0);
	xnu_dt_prop_str(&w, "name", "memory");
	reg[0] = mem_base;
	reg[1] = mem_size;
	xnu_dt_prop(&w, "reg", reg, sizeof(reg));

	/* /cpus with one processor */
	xnu_dt_node(&w, 1, 1);
	xnu_dt_prop_str(&w, "name", "cpus");
	xnu_dt_node(&w, 2, 0);
	xnu_dt_prop_str(&w, "name", "cpu0");
	xnu_dt_prop_str(&w, "device_type", "cpu");

	/* End of the node list. */
	xnu_dt_node(&w, 0, 0);

	if (w.next > w.end)
		return 0;
	return (uint32_t)(w.next - buffer);
}

#endif /* _XNU_LOADER_DEVICETREE_H_ */

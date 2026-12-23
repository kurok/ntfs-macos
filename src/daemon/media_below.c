/* SPDX-License-Identifier: GPL-2.0-or-later */
/* All media of one disk, from the I/O Registry (ntfsmac_media_below(), eject.h). It only reads. */
#include "eject.h"

#include <string.h>

#include "da_filter.h"

#if defined(__APPLE__)

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOBSD.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/storage/IOMedia.h>

/* Add the BSD name of a medium. False: it has none, or there is no room. */
static bool add_name(io_registry_entry_t e, ntfsmac_media_list *l)
{
	CFTypeRef v = IORegistryEntryCreateCFProperty(e, CFSTR(kIOBSDNameKey), kCFAllocatorDefault, 0);
	bool ok = v != NULL && CFGetTypeID(v) == CFStringGetTypeID() && l->count < NTFSMAC_MEDIA_MAX &&
		  CFStringGetCString((CFStringRef)v, l->names[l->count], sizeof l->names[0], kCFStringEncodingUTF8);

	if (v != NULL)
		CFRelease(v);
	if (ok)
		l->count++;
	return ok;
}

ntfsmac_dmn_status ntfsmac_media_below(const char *whole, ntfsmac_media_list *out)
{
	io_iterator_t it = IO_OBJECT_NULL;
	io_service_t top;
	io_registry_entry_t e;
	bool ok;

	memset(out, 0, sizeof *out);
	if (!ntfsmac_da_bsd_name_valid(whole))
		return NTFSMAC_DMN_E_INVAL;
	top = IOServiceGetMatchingService(kIOMainPortDefault, IOBSDNameMatching(kIOMainPortDefault, 0, whole));
	if (top == IO_OBJECT_NULL)
		return NTFSMAC_DMN_E_IO;
	ok = add_name(top, out) && IORegistryEntryCreateIterator(top, kIOServicePlane, kIORegistryIterateRecursively,
								 &it) == KERN_SUCCESS;
	while (ok && (e = IOIteratorNext(it)) != IO_OBJECT_NULL) {
		if (IOObjectConformsTo(e, kIOMediaClass))
			ok = add_name(e, out);
		IOObjectRelease(e);
	}
	if (ok && !IOIteratorIsValid(it)) /* the registry changed meanwhile: a medium can be missing */
		ok = false;
	if (it != IO_OBJECT_NULL)
		IOObjectRelease(it);
	IOObjectRelease(top);
	if (ok)
		return NTFSMAC_DMN_OK;
	return out->count >= NTFSMAC_MEDIA_MAX ? NTFSMAC_DMN_E_RANGE : NTFSMAC_DMN_E_IO;
}

#else

ntfsmac_dmn_status ntfsmac_media_below(const char *whole, ntfsmac_media_list *out)
{
	(void)whole;
	memset(out, 0, sizeof *out);
	return NTFSMAC_DMN_E_NOTIMPL;
}

#endif

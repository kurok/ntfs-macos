/* Measure kDADiskDescriptionMediaPathKey and other identities for BSD names (T-M7-29 step 1). */
#include <CoreFoundation/CoreFoundation.h>
#include <DiskArbitration/DiskArbitration.h>
#include <IOKit/IOKitLib.h>
#include <stdio.h>
#include <string.h>
static void show(DASessionRef s, const char *bsd)
{
	DADiskRef d = DADiskCreateFromBSDName(kCFAllocatorDefault, s, bsd);
	if (d == NULL) { printf("%s: no disk\n", bsd); return; }
	CFDictionaryRef desc = DADiskCopyDescription(d);
	CFTypeRef v = desc ? CFDictionaryGetValue(desc, kDADiskDescriptionMediaPathKey) : NULL;
	if (v == NULL)
		printf("%s: media_path ABSENT\n", bsd);
	else if (CFGetTypeID(v) != CFStringGetTypeID())
		printf("%s: media_path NOT A STRING\n", bsd);
	else {
		char buf[4096];
		CFIndex n = CFStringGetLength(v);
		Boolean ok = CFStringGetCString(v, buf, sizeof buf, kCFStringEncodingUTF8);
		printf("%s: media_path len=%ld utf8=%zu fits128=%s value=%s\n", bsd, (long)n,
		       ok ? strlen(buf) : 0, ok && strlen(buf) < 128 ? "yes" : "NO", ok ? buf : "?");
	}
	io_service_t m = DADiskCopyIOMedia(d);
	if (m) {
		uint64_t id = 0;
		io_string_t p;
		IORegistryEntryGetRegistryEntryID(m, &id);
		if (IORegistryEntryGetPath(m, kIOServicePlane, p) != KERN_SUCCESS) p[0] = 0;
		printf("%s: registry_id=0x%llx ioservice_path_len=%zu\n", bsd, (unsigned long long)id, strlen(p));
		IOObjectRelease(m);
	}
	if (desc) CFRelease(desc);
	CFRelease(d);
}
int main(int argc, char **argv)
{
	DASessionRef s = DASessionCreate(kCFAllocatorDefault);
	for (int i = 1; i < argc; i++) show(s, argv[i]);
	CFRelease(s);
	return 0;
}

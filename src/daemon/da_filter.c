/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Pure helpers of the Disk Arbitration module. See da_filter.h. */
#include "da_filter.h"

#include <stdio.h>
#include <string.h>

#define GPT_BASIC_DATA "EBD0A0A2-B9E5-4433-87C0-68B6B72699C7"
#define MBR_NTFS "Windows_NTFS"
#define NUM_MAX 6

static bool equal_nocase(const char *a, const char *b)
{
	for (; *a != '\0' && *b != '\0'; a++, b++) {
		char x = *a, y = *b;

		if (x >= 'a' && x <= 'z')
			x = (char)(x - 'a' + 'A');
		if (y >= 'a' && y <= 'z')
			y = (char)(y - 'a' + 'A');
		if (x != y)
			return false;
	}
	return *a == *b;
}

static size_t digits(const char *s)
{
	size_t n = 0;

	while (s[n] >= '0' && s[n] <= '9')
		n++;
	return n;
}

bool ntfsmac_da_bsd_name_valid(const char *name)
{
	size_t n;

	if (name == NULL || strncmp(name, "disk", 4) != 0)
		return false;
	name += 4;
	n = digits(name);
	if (n == 0 || n > NUM_MAX)
		return false;
	name += n;
	if (*name == '\0')
		return true;
	if (*name != 's')
		return false;
	name++;
	n = digits(name);
	return n != 0 && n <= NUM_MAX && name[n] == '\0';
}

bool ntfsmac_da_content_is_candidate(const char *content, bool whole)
{
	if (content == NULL || content[0] == '\0')
		return whole;
	return equal_nocase(content, MBR_NTFS) || equal_nocase(content, GPT_BASIC_DATA);
}

bool ntfsmac_da_is_macfuse_backing(uint64_t size_bytes, bool whole, const char *content,
				   const char *model, const char *protocol)
{
	return whole && size_bytes == NTFSMAC_DA_MACFUSE_BACKING_BYTES &&
	       (content == NULL || content[0] == '\0') && model != NULL &&
	       strcmp(model, "Disk Image") == 0 && protocol != NULL &&
	       strcmp(protocol, "Virtual Interface") == 0;
}

void ntfsmac_da_kind_normalize(const char *raw, bool present, char *out, size_t cap)
{
	size_t i, n;

	if (out == NULL || cap == 0)
		return;
	out[0] = '\0';
	if (raw == NULL) {
		if (present && cap > 1)
			strcpy(out, NTFSMAC_DA_KIND_UNREADABLE);
		return;
	}
	n = strlen(raw);
	if (n == 0)
		return;
	if (n >= cap)
		goto unreadable;
	for (i = 0; i < n; i++) {
		char c = raw[i];

		if (c >= 'A' && c <= 'Z')
			c = (char)(c - 'A' + 'a');
		if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' ||
		      c == '-'))
			goto unreadable;
		out[i] = c;
	}
	out[n] = '\0';
	return;
unreadable:
	if (cap > 1)
		strcpy(out, NTFSMAC_DA_KIND_UNREADABLE);
	else
		out[0] = '\0';
}

void ntfsmac_da_table_init(ntfsmac_da_table *t)
{
	memset(t, 0, sizeof *t);
}

static int find(const ntfsmac_da_table *t, const char *name)
{
	unsigned i;

	if (name == NULL)
		return -1;
	for (i = 0; i < t->count; i++)
		if (strcmp(t->names[i], name) == 0)
			return (int)i;
	return -1;
}

bool ntfsmac_da_table_add(ntfsmac_da_table *t, const char *name)
{
	if (!ntfsmac_da_bsd_name_valid(name) || strlen(name) >= NTFSMAC_DA_NAME_MAX)
		return false;
	if (find(t, name) >= 0)
		return true;
	if (t->count >= NTFSMAC_DA_TABLE_MAX)
		return false;
	strcpy(t->names[t->count], name);
	t->flags[t->count] = false;
	t->count++;
	return true;
}

bool ntfsmac_da_table_remove(ntfsmac_da_table *t, const char *name, bool *flag)
{
	int i = find(t, name);

	if (i < 0)
		return false;
	if (flag != NULL)
		*flag = t->flags[i];
	t->count--;
	if ((unsigned)i != t->count) {
		memcpy(t->names[i], t->names[t->count], NTFSMAC_DA_NAME_MAX);
		t->flags[i] = t->flags[t->count];
	}
	t->names[t->count][0] = '\0';
	t->flags[t->count] = false;
	return true;
}

bool ntfsmac_da_table_contains(const ntfsmac_da_table *t, const char *name)
{
	return find(t, name) >= 0;
}

bool ntfsmac_da_table_set_flag(ntfsmac_da_table *t, const char *name, bool flag)
{
	int i = find(t, name);

	if (i < 0)
		return false;
	t->flags[i] = flag;
	return true;
}

bool ntfsmac_da_table_get_flag(const ntfsmac_da_table *t, const char *name, bool *flag)
{
	int i = find(t, name);

	if (i < 0)
		return false;
	*flag = t->flags[i];
	return true;
}

void ntfsmac_da_fuse_init(ntfsmac_da_fuse_table *t)
{
	memset(t, 0, sizeof *t);
}

static int fuse_find(const ntfsmac_da_fuse_table *t, const char *name)
{
	unsigned i;

	if (name == NULL)
		return -1;
	for (i = 0; i < t->count; i++)
		if (strcmp(t->names[i], name) == 0)
			return (int)i;
	return -1;
}

bool ntfsmac_da_fuse_add(ntfsmac_da_fuse_table *t, const char *name, const char *path)
{
	int i;

	if (!ntfsmac_da_bsd_name_valid(name) || strlen(name) >= NTFSMAC_DA_NAME_MAX)
		return false;
	if (path == NULL || path[0] == '\0' || strlen(path) >= NTFSMAC_DA_FUSE_PATH_MAX)
		return false;
	i = fuse_find(t, name);
	if (i < 0) {
		if (t->count >= NTFSMAC_DA_TABLE_MAX)
			return false;
		i = (int)t->count++;
		strcpy(t->names[i], name);
	}
	strcpy(t->paths[i], path);
	return true;
}

bool ntfsmac_da_fuse_take(ntfsmac_da_fuse_table *t, const char *name, char *path, size_t cap)
{
	int i = fuse_find(t, name);

	if (i < 0)
		return false;
	if (path != NULL && cap > 0) {
		strncpy(path, t->paths[i], cap - 1);
		path[cap - 1] = '\0';
	}
	t->count--;
	if ((unsigned)i != t->count) {
		memcpy(t->names[i], t->names[t->count], NTFSMAC_DA_NAME_MAX);
		memcpy(t->paths[i], t->paths[t->count], NTFSMAC_DA_FUSE_PATH_MAX);
	}
	t->names[t->count][0] = '\0';
	t->paths[t->count][0] = '\0';
	return true;
}

void ntfsmac_da_note_init(ntfsmac_da_note_table *t)
{
	memset(t, 0, sizeof *t);
}

static int note_find(const ntfsmac_da_note_table *t, const char *name)
{
	unsigned i;

	for (i = 0; i < t->count; i++)
		if (strcmp(t->names[i], name) == 0)
			return (int)i;
	return -1;
}

static void note_drop(ntfsmac_da_note_table *t, unsigned i)
{
	t->count--;
	if (i != t->count) {
		memcpy(t->names[i], t->names[t->count], NTFSMAC_DA_NAME_MAX);
		t->state[i] = t->state[t->count];
		t->seq[i] = t->seq[t->count];
	}
}

bool ntfsmac_da_note_changed(ntfsmac_da_note_table *t, const char *name, unsigned char state)
{
	unsigned i, slot;
	int f;

	if (!ntfsmac_da_bsd_name_valid(name) || strlen(name) >= NTFSMAC_DA_NAME_MAX)
		return state != 0;
	f = note_find(t, name);
	if (f >= 0) {
		if (t->state[f] == state)
			return false;
		if (state == 0) { /* back to a kept path: forgotten, so a later failure is logged again */
			note_drop(t, (unsigned)f);
			return false;
		}
		t->state[f] = state;
		return true;
	}
	if (state == 0)
		return false;
	if (t->count < NTFSMAC_DA_TABLE_MAX) {
		slot = t->count++;
	} else {
		slot = 0; /* full: the entry recorded first gives way */
		for (i = 1; i < t->count; i++)
			if (t->seq[i] < t->seq[slot])
				slot = i;
	}
	snprintf(t->names[slot], NTFSMAC_DA_NAME_MAX, "%s", name);
	t->state[slot] = state;
	t->seq[slot] = t->seq_next++;
	return true;
}

void ntfsmac_da_note_forget(ntfsmac_da_note_table *t, const char *name)
{
	int f;

	if (name == NULL)
		return;
	f = note_find(t, name);
	if (f >= 0)
		note_drop(t, (unsigned)f);
}

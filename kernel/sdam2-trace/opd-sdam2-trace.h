// SPDX-License-Identifier: GPL-2.0-only
#ifndef OPD_SDAM2_TRACE_H
#define OPD_SDAM2_TRACE_H

static inline unsigned char opd_diag(const char *reason)
{
	static const char * const names[] = {
		"ok", "tree", "board", "memory", "project", "alignment", "topology"
	};
	unsigned int i;

	if (!reason)
		return 0;
	for (i = 0; i < 7; i++)
		if (!strcmp(names[i], reason))
			return i;
	return 0xff;
}

void opd_s9_gate(unsigned int profile, bool aligned, unsigned char diag);
void opd_s9_registered(void);
void opd_s9_reset(void);
#endif

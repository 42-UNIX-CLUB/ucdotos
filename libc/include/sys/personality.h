// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef _SYS_PERSONALITY_H
#define _SYS_PERSONALITY_H
/* personality (Linux). The kernel keeps the value and acts on none of its flags. */
#define PER_LINUX 0
int personality(unsigned long);
#endif

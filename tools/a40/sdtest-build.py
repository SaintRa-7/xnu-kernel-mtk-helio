#!/usr/bin/env python3
"""Tree only: the self-test on by default, and a stop after it (the watchdog resets; sboot shows the lines)."""
import sys
p = sys.argv[1]
s = open(p).read()
s = s.replace('uint32_t on = 1, test = 0;', 'uint32_t on = 1, test = 1;', 1)
old = '''	if (test) {
		self_test();
	}
}'''
new = '''	if (test) {
		self_test();
		printf("sdcard test: stopping here (test build): reset in <60 s\\n");
		delay(1000000);
		(void)ml_set_interrupts_enabled(FALSE);
		for (;;) {
			__builtin_arm_wfe();
		}
	}
}'''
assert old in s
s = s.replace(old, new, 1)
s = s.replace('#include <sys/a40_sdcard.h>', '#include <sys/a40_sdcard.h>\nextern boolean_t ml_set_interrupts_enabled(boolean_t enable);', 1)
open(p, 'w').write(s)
print('test build: self-test on, stop after it')

# Host test. Needs libmgba-dev and gba/linktest/linktest.gba.
ROM := ../../gba/linktest/linktest.gba

.PHONY: test clean
link_test: link_test.c ../../source/arm11/link_channel.c ../../source/arm11/link_rfu.c ../../include/link_proto.h ../../include/link_rfu.h ../../include/arm11/link_channel.h
	$(CC) -std=gnu11 -O2 -Wall -Wextra -isystem /usr/include -I../../include link_test.c ../../source/arm11/link_channel.c ../../source/arm11/link_rfu.c -lmgba -o $@

test: run-clean run-skew run-noise run-stall run-late run-off
run-%: link_test
	./link_test $(ROM) $*

rfu_link_test: rfu_link_test.c ../../source/arm11/link_channel.c ../../source/arm11/link_rfu.c ../../include/link_proto.h ../../include/link_rfu.h ../../include/arm11/link_channel.h
	$(CC) -std=gnu11 -O2 -Wall -Wextra -I../../include rfu_link_test.c ../../source/arm11/link_channel.c ../../source/arm11/link_rfu.c -o $@

test-rfu: rfu_link_test
	./rfu_link_test

ir_link_test: ir_link_test.c ../../source/arm11/rfu_ir.c ../../source/arm11/link_rfu.c ../../include/arm11/rfu_ir.h ../../include/link_rfu.h ../../include/link_proto.h
	$(CC) -std=gnu11 -O2 -Wall -Wextra -DRFU_IR_HOST_TEST -I../../include ir_link_test.c ../../source/arm11/rfu_ir.c ../../source/arm11/link_rfu.c -o $@

test-ir: ir_link_test
	./ir_link_test

clean:
	rm -f link_test rfu_link_test ir_link_test

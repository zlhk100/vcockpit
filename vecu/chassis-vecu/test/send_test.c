/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 Lei Zhou
 */
/* Host test of how main.c counts and reports send errors. */
int vecu_main(void);
#define main vecu_main
#include "../src/main.c"
#undef main

static unsigned int check(bool ok, const char *what)
{
	if (!ok) {
		(void)printf("FAIL %s\n", what);
		return 1U;
	}
	return 0U;
}

int main(void)
{
	struct stub_can stub = { 0 };
	const struct device can = { .stub = &stub };
	struct vecu v = { .can = &can };
	unsigned int failed = 0U;
	unsigned int reports = 0U;

	/* Good sends: nothing counted; a callback and the 5 ms limit are passed. */
	send_due(&v, 0);
	failed += check(stub.calls == 3U && stub.had_callback && stub.timeout_ms == 5,
			"three frames, callback, 5 ms");
	failed += check(send_failures(&v) == 0U && v.count.sent[TX_SPEED] == 1U, "no failure");

	/* Refused or timed out: counted by send_frame, not counted as sent. */
	stub.send_result = -EAGAIN;
	send_due(&v, 100);
	failed += check(stub.calls == 6U, "one try for each frame, no retry in the tick");
	failed += check(send_failures(&v) == 3U && v.count.send_failed == 3U, "refused counted");
	failed += check(v.count.sent[TX_SPEED] == 1U && v.count.sent[TX_LAMPS] == 1U &&
			v.count.sent[TX_BRAKE] == 1U, "refused not counted as sent");

	/* Accepted, then failed on the bus: counted by the callback. */
	stub.send_result = 0;
	stub.completion_error = -EIO;
	send_due(&v, 200);
	failed += check(atomic_get(&v.tx_errors) == 3 && send_failures(&v) == 6U,
			"completion errors counted");
	stub.completion_error = 0;
	send_due(&v, 300);
	failed += check(send_failures(&v) == 6U, "good completion not counted");

	/* A changed lamp whose frame is refused is sent again in the next tick. */
	v.signals.turn_left = true;
	stub.send_result = -EAGAIN;
	stub.calls = 0U;
	send_due(&v, 310);
	stub.send_result = 0;
	send_due(&v, 320);
	send_due(&v, 330);
	failed += check(stub.calls == 2U && send_failures(&v) == 7U, "change sent in next tick");

	/* New failures every tick for 5 s: at most one report a second. */
	v.next_status = 1000000;
	stub.send_result = -EAGAIN;
	for (int64_t t = 1000; t < 6000; t += TICK_MS) {
		const int64_t before = v.next_error_report;

		send_due(&v, t);
		report(&v, t);
		reports += v.next_error_report != before ? 1U : 0U;
	}
	failed += check(reports == 5U, "one report a second");

	(void)printf("chassis-vecu send test: %s (%u failed)\n", failed == 0U ? "PASS" : "FAIL",
		     failed);
	return failed == 0U ? 0 : 1;
}

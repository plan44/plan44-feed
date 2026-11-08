/* SPDX-License-Identifier: GPL-2.0-only */
#include <sys/ioctl.h>
#include <fcntl.h>
#include <unistd.h>
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <errno.h>
#include <inttypes.h>
#include "p44ws232.h"

static uint32_t number(const char *s)
{
	char *end;
	unsigned long long value;

	errno = 0;
	value = strtoull(s, &end, 10);
	if (errno || !*s || *end || value > UINT32_MAX) {
		fprintf(stderr, "Invalid number: %s\n", s);
		exit(2);
	}
	return value;
}

int main(int argc, char **argv)
{
	struct p44ws232_config config;
	uint32_t baud = 0, reset = 0;
	int set_baud = 0, set_reset = 0, opt, fd, ret = 1;

	while ((opt = getopt(argc, argv, "b:t:h")) != -1) {
		switch (opt) {
		case 'b': baud = number(optarg); set_baud = 1; break;
		case 't': reset = number(optarg); set_reset = 1; break;
		default:
			fprintf(stderr, "Usage: %s [-b baud] [-t treset_us] DEVICE\n", argv[0]);
			return opt == 'h' ? 0 : 2;
		}
	}
	if (argc - optind != 1) {
		fprintf(stderr, "Usage: %s [-b baud] [-t treset_us] DEVICE\n", argv[0]);
		return 2;
	}
	fd = open(argv[optind], set_baud || set_reset ? O_WRONLY : O_RDONLY);
	if (fd < 0) { perror("open device"); return 1; }
	if (ioctl(fd, P44WS232_IOC_GET_CONFIG, &config)) { perror("get config"); goto out; }
	if (set_baud || set_reset) {
		if (set_baud) config.baud = baud;
		if (set_reset) config.treset_us = reset;
		if (ioctl(fd, P44WS232_IOC_SET_CONFIG, &config)) { perror("set config"); goto out; }
	}
	printf("baud=%" PRIu32 " treset_us=%" PRIu32 "\n", config.baud, config.treset_us);
	ret = 0;
out:
	close(fd);
	return ret;
}

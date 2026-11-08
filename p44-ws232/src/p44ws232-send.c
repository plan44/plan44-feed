/* SPDX-License-Identifier: GPL-2.0-only */
/* Read a whole pre-encoded frame, then issue exactly one device write. */
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
	struct stat st;
	unsigned char *data;
	size_t used = 0, len;
	ssize_t n;
	int input, output, ret = 1;
	int wait = 0;

	if (argc == 4 && !strcmp(argv[1], "--wait")) {
		wait = 1;
		argv++;
		argc--;
	}

	if (argc != 3) {
		fprintf(stderr, "Usage: p44ws232-send [--wait] /dev/p44ws232-uartN encoded-frame-file\n");
		return 2;
	}
	input = open(argv[2], O_RDONLY);
	if (input < 0) { perror("open frame"); return 1; }
	if (fstat(input, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
	    st.st_size > 1024 * 1024) {
		fprintf(stderr, "Frame must be a nonempty regular file, at most 1 MiB\n");
		close(input);
		return 1;
	}
	len = st.st_size;
	data = malloc(len);
	if (!data) { perror("allocate frame"); close(input); return 1; }
	while (used < len) {
		n = read(input, data + used, len - used);
		if (n < 0 && errno == EINTR) continue;
		if (n <= 0) { fprintf(stderr, "Cannot read complete frame\n"); goto input_out; }
		used += n;
	}
	output = open(argv[1], O_WRONLY);
	if (output < 0) { perror("open device"); goto input_out; }
	/* Never retry a partially sent frame as another frame. */
	n = write(output, data, len);
	if (n < 0) perror("send frame");
	else if ((size_t)n != len) fprintf(stderr, "Incomplete frame: %zd/%zu\n", n, len);
	else if (wait && fsync(output)) perror("wait for frame");
	else ret = 0;
	close(output);
input_out:
	close(input);
	free(data);
	return ret;
}

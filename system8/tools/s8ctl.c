/* SPDX-License-Identifier: GPL-2.0 */
/*
 * s8ctl: sends one command to the window server's back door and prints
 * what comes back.
 *
 *   s8ctl click 100 50
 *   s8ctl windows
 *   s8ctl shot /tmp/screen.ppm
 *
 * The commands are listed at the top of server/control.c. The exit status
 * is 0 if the server's last line was "ok".
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>

#include "s8/proto.h"

int main(int argc, char **argv)
{
	struct sockaddr_un addr = { .sun_family = AF_UNIX };
	const char *base = getenv(S8_SOCKET_ENV);
	char line[1024] = "", buf[4096], tail[64] = "";
	int fd, n, i, used = 0;

	if (argc < 2) {
		fprintf(stderr, "usage: s8ctl COMMAND [ARGUMENT...]\n");
		return 2;
	}
	for (i = 1; i < argc; i++)
		used += snprintf(line + used, sizeof(line) - used - 2, "%s%s",
				 i > 1 ? " " : "", argv[i]);
	strcat(line, "\n");
	snprintf(addr.sun_path, sizeof(addr.sun_path), "%s.ctl",
		 base ? base : S8_SOCKET_DEFAULT);
	fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0 || connect(fd, (struct sockaddr *)&addr, sizeof(addr))) {
		perror(addr.sun_path);
		return 1;
	}
	if (write(fd, line, strlen(line)) < 0) {
		perror("s8ctl");
		return 1;
	}
	while ((n = read(fd, buf, sizeof(buf))) > 0) {
		fwrite(buf, 1, n, stdout);
		/* Keep the end of what has come, to see how it finished. */
		if (n >= (int)sizeof(tail) - 1) {
			memcpy(tail, buf + n - (sizeof(tail) - 1),
			       sizeof(tail) - 1);
		} else {
			int keep = strlen(tail);

			if (keep + n > (int)sizeof(tail) - 1) {
				memmove(tail, tail + keep + n - (sizeof(tail) - 1),
					sizeof(tail) - 1 - n);
				keep = sizeof(tail) - 1 - n;
			}
			memcpy(tail + keep, buf, n);
			tail[keep + n] = 0;
		}
	}
	close(fd);
	n = strlen(tail);
	return n >= 3 && !strcmp(tail + n - 3, "ok\n") &&
	       (n == 3 || tail[n - 4] == '\n') ? 0 : 1;
}

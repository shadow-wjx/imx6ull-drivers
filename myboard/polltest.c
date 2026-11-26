#include <stdio.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

int main(void)
{
	int fd = open("/dev/myboard", O_RDONLY | O_NONBLOCK);
	struct pollfd pfd = { .fd = fd, .events = POLLIN };
	char buf[64];
	int ret;

	if (fd < 0) {
		perror("open");
		return 1;
	}

	while (1) {
		ret = poll(&pfd, 1, 5000);
		if (ret < 0) {
			perror("poll");
			break;
		}
		if (ret == 0) {
			printf("-- 5s timeout --\n");
			fflush(stdout);
			continue;
		}
		if (pfd.revents & POLLIN) {
			ret = read(fd, buf, sizeof(buf) - 1);
			if (ret > 0) {
				buf[ret] = '\0';
				printf("%s", buf);
				fflush(stdout);
			}
		}
	}
	return 0;
}

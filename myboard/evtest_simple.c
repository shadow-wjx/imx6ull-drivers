#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <linux/input.h>

int main(int argc, char **argv)
{
	struct input_event ev;
	int fd;

	if (argc < 2) {
		fprintf(stderr, "usage: %s /dev/input/eventN\n", argv[0]);
		return 1;
	}

	fd = open(argv[1], O_RDONLY);
	if (fd < 0) {
		perror("open");
		return 1;
	}

	while (read(fd, &ev, sizeof(ev)) == sizeof(ev)) {
		if (ev.type == EV_KEY)
			printf("key %d %s\n", ev.code,
			       ev.value ? "pressed" : "released");
		else if (ev.type == EV_SYN) {
			if (ev.code == SYN_DROPPED)
				printf("!!! SYN_DROPPED: events lost !!!\n");
			else
				printf("--- sync ---\n");
		}
	}
	return 0;
}

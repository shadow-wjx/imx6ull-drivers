#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
#include <linux/input.h>

static void set_led(int fd, int on)
{
	if (on)
		write(fd, "on", 2);
	else
		write(fd, "off", 3);
}

int main(int argc, char **argv)
{
	struct input_event ev;
	int ifd, lfd, led = 0;

	if (argc < 3) {
		fprintf(stderr, "usage: %s /dev/input/eventN /dev/myboard\n",
			argv[0]);
		return 1;
	}

	ifd = open(argv[1], O_RDONLY);
	if (ifd < 0) {
		perror("open input");
		return 1;
	}

	lfd = open(argv[2], O_WRONLY);
	if (lfd < 0) {
		perror("open myboard");
		return 1;
	}

	while (read(ifd, &ev, sizeof(ev)) == sizeof(ev)) {
		if (ev.type != EV_KEY || ev.value != 1)
			continue;

		switch (ev.code) {
		case KEY_PROG1:
			led = !led;
			set_led(lfd, led);
			printf("short press -> led %s\n", led ? "on" : "off");
			break;
		case KEY_PROG2:
			led = 1;
			set_led(lfd, led);
			printf("long press  -> led on\n");
			break;
		case KEY_PROG3:
			led = 0;
			set_led(lfd, led);
			printf("double click -> led off\n");
			break;
		}
		fflush(stdout);
	}
	return 0;
}

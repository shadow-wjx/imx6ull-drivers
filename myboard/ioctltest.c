#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <errno.h>
#include <string.h>

#define MYBOARD_MAGIC 'k'

struct myboard_status {
	int led;
	int pressed;
	unsigned int count;
};

#define MYBOARD_GET_STATUS _IOR(MYBOARD_MAGIC, 0, struct myboard_status)
#define MYBOARD_SET_LED    _IOW(MYBOARD_MAGIC, 1, int)
#define MYBOARD_RESET      _IO(MYBOARD_MAGIC, 2)

static void show(int fd, const char *tag)
{
	struct myboard_status st;

	if (ioctl(fd, MYBOARD_GET_STATUS, &st) < 0) {
		printf("%s: GET_STATUS failed: %s\n", tag, strerror(errno));
		return;
	}
	printf("%s: led=%d pressed=%d count=%u\n",
	       tag, st.led, st.pressed, st.count);
}

int main(void)
{
	int fd = open("/dev/myboard", O_RDONLY);
	int v;

	if (fd < 0) {
		perror("open");
		return 1;
	}

	show(fd, "init");

	v = 1;
	if (ioctl(fd, MYBOARD_SET_LED, &v) < 0)
		printf("SET_LED(1) failed: %s\n", strerror(errno));
	show(fd, "set 1");

	sleep(3);

	v = 0;
	if (ioctl(fd, MYBOARD_SET_LED, &v) < 0)
		printf("SET_LED(0) failed: %s\n", strerror(errno));
	show(fd, "set 0");

	if (ioctl(fd, MYBOARD_RESET) < 0)
		printf("RESET failed: %s\n", strerror(errno));
	show(fd, "reset");

	close(fd);
	return 0;
}
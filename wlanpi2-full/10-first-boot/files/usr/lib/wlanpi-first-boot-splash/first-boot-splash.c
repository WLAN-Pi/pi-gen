/*
 * first-boot-splash FRAME: draw a raw 128x128 RGB565 frame on the front panel.
 * Adapted from wlanpi-fpms splash/fpms-splash.c.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */
#include <fcntl.h>
#include <linux/gpio.h>
#include <linux/i2c-dev.h>
#include <linux/spi/spidev.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#define SPI_DEV "/dev/spidev0.0"
#define I2C_DEV "/dev/i2c-1"
#define PRO_GAUGE_ADDR 0x55
#define SPI_WAIT_MS 5000
#define I2C_WAIT_MS 5000
#define FRAME_BYTES (128 * 128 * 2)
#define END 0xFFFF

static const uint16_t st7735_init[] = {
	0x1B1, 0x01, 0x2C, 0x2D,
	0x1B2, 0x01, 0x2C, 0x2D,
	0x1B3, 0x01, 0x2C, 0x2D, 0x01, 0x2C, 0x2D,
	0x1B4, 0x07,
	0x1C0, 0xA2, 0x02, 0x84,
	0x1C1, 0xC5,
	0x1C2, 0x0A, 0x00,
	0x1C3, 0x8A, 0x2A,
	0x1C4, 0x8A, 0xEE,
	0x1C5, 0x0E,
	0x1E0, 0x0F, 0x1A, 0x0F, 0x18, 0x2F, 0x28, 0x20, 0x22,
	       0x1F, 0x1B, 0x23, 0x37, 0x00, 0x07, 0x02, 0x10,
	0x1E1, 0x0F, 0x1B, 0x0F, 0x17, 0x33, 0x2C, 0x29, 0x2E,
	       0x30, 0x30, 0x39, 0x3F, 0x00, 0x07, 0x03, 0x10,
	0x1F0, 0x01,
	0x1F6, 0x00,
	0x13A, 0x05,
	0x136, 0x68,
	END,
};

static const uint16_t ssd1351_init[] = {
	0x1FD, 0x12, 0x1FD, 0xB1, 0x1AE, 0x1B3, 0xF1, 0x1CA, 0x7F,
	0x115, 0x00, 0x7F, 0x175, 0x00, 0x7F, 0x1A0, 0x74, 0x1A1, 0x00,
	0x1A2, 0x00, 0x1B5, 0x00, 0x1AB, 0x01, 0x1B1, 0x32,
	0x1B4, 0xA0, 0xB5, 0x55, 0x1BE, 0x05, 0x1C7, 0x0F, 0x1B6, 0x01,
	0x1A6, 0x1C1, 0x80, 0x80, 0x80, 0x15C,
	END,
};

static const uint16_t st7735_window[] = {
	0x12A, 0, 1, 0, 128, 0x12B, 0, 2, 0, 129, 0x12C, END,
};

static int spi, lines, dc_idx, failed;

static void msleep(int ms)
{
	struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
	nanosleep(&ts, NULL);
}

/* Device nodes can appear after this early unit starts. */
static int open_wait(const char *path, int flags, int ms)
{
	int fd, i;

	for (i = 0; (fd = open(path, flags)) < 0 && i < ms / 20; i++)
		msleep(20);
	return fd;
}

static int is_pro(void)
{
	char model[64] = "", byte;
	int fd = open("/proc/device-tree/model", O_RDONLY), pro;

	if (fd >= 0) {
		if (read(fd, model, sizeof(model) - 1) < 0)
			model[0] = 0;
		close(fd);
	}
	if (!strstr(model, "Compute Module 4"))
		return 0;
	fd = open_wait(I2C_DEV, O_RDWR, I2C_WAIT_MS);
	if (fd < 0)
		return 0;
	/* The battery_gauge overlay binds its driver with no gauge fitted, so ask the chip. */
	pro = ioctl(fd, I2C_SLAVE_FORCE, PRO_GAUGE_ADDR) == 0 && read(fd, &byte, 1) == 1;
	close(fd);
	return pro;
}

/* The header chip's number differs between Pi 5 kernels. */
static int open_header_chip(void)
{
	static const char *const labels[] = {
		"pinctrl-bcm2835", "pinctrl-bcm2711", "pinctrl-rp1",
	};
	struct gpiochip_info info;
	char path[32];
	int fd, i, j;

	for (i = 0; i < 32; i++) {
		snprintf(path, sizeof(path), "/dev/gpiochip%d", i);
		fd = open(path, O_RDWR);
		if (fd < 0)
			continue;
		if (!ioctl(fd, GPIO_GET_CHIPINFO_IOCTL, &info))
			for (j = 0; j < 3; j++)
				if (!strcmp(info.label, labels[j]))
					return fd;
		close(fd);
	}
	return open("/dev/gpiochip0", O_RDWR);
}

static void set_line(int idx, int on)
{
	struct gpio_v2_line_values v = { .bits = (uint64_t)on << idx, .mask = 1ULL << idx };
	if (ioctl(lines, GPIO_V2_LINE_SET_VALUES_IOCTL, &v) < 0)
		failed = 1;
}

static void spi_write(const uint8_t *buf, size_t len)
{
	/* spidev's default bufsiz is 4096. */
	while (len) {
		size_t n = len > 4096 ? 4096 : len;
		if (write(spi, buf, n) != (ssize_t)n) {
			failed = 1;
			return;
		}
		buf += n;
		len -= n;
	}
}

static void send(const uint16_t *seq)
{
	for (; *seq != END; seq++) {
		uint8_t b = *seq & 0xFF;
		set_line(dc_idx, !(*seq & 0x100));
		spi_write(&b, 1);
	}
}

int main(int argc, char **argv)
{
	static uint8_t frame[FRAME_BYTES + 1];
	int st7735, fd;
	ssize_t len;

	if (argc != 2) {
		fprintf(stderr, "usage: first-boot-splash FRAME\n");
		return 2;
	}
	fd = open(argv[1], O_RDONLY);
	if (fd < 0) {
		perror(argv[1]);
		return 1;
	}
	len = read(fd, frame, sizeof(frame));
	close(fd);
	if (len != FRAME_BYTES) {
		fprintf(stderr, "%s: not a %d-byte frame\n", argv[1], FRAME_BYTES);
		return 1;
	}

	/* No spidev means no panel. */
	spi = open_wait(SPI_DEV, O_WRONLY, SPI_WAIT_MS);
	if (spi < 0)
		return 0;
	st7735 = !is_pro();
	printf("panel: %s\n", st7735 ? "st7735" : "ssd1351");
	uint8_t mode = SPI_MODE_0;
	uint32_t speed = st7735 ? 40000000 : 8000000;
	ioctl(spi, SPI_IOC_WR_MODE, &mode);
	ioctl(spi, SPI_IOC_WR_MAX_SPEED_HZ, &speed);

	struct gpio_v2_line_request req = {
		.offsets = { st7735 ? 27 : 25, st7735 ? 25 : 24, 24 },
		.num_lines = st7735 ? 3 : 2,
		.config.flags = GPIO_V2_LINE_FLAG_OUTPUT,
	};
	strcpy(req.consumer, "first-boot-splash");
	fd = open_header_chip();
	if (fd < 0 || ioctl(fd, GPIO_V2_GET_LINE_IOCTL, &req) < 0) {
		perror("first-boot-splash: gpio");
		return 1;
	}
	close(fd);
	lines = req.fd;
	dc_idx = 1;

	set_line(0, 1);
	msleep(10);
	set_line(0, 0);
	msleep(10);
	set_line(0, 1);
	msleep(10);

	if (st7735) {
		send(st7735_init);
		send((const uint16_t[]){ 0x111, END });
		msleep(120);
		send((const uint16_t[]){ 0x129, END });
		send(st7735_window);
	} else {
		send(ssd1351_init);
	}
	set_line(dc_idx, 1);
	spi_write(frame, FRAME_BYTES);
	if (failed) {
		perror("first-boot-splash");
		return 1;
	}
	if (st7735)
		set_line(2, 1); /* backlight last: blank controller RAM is white */
	else
		send((const uint16_t[]){ 0x1AF, END });
	return 0;
}

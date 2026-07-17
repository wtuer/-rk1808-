#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <linux/input.h>
#include <linux/fb.h>

#define W 1024
#define H 600

/* 全局变量：framebuffer 映射地址 */
static unsigned int *fb_map;
static int fb_fd;

/* ========== 1. 触摸事件（压力+坐标） ========== */
/* 阻塞等待一次松手，返回松手时的坐标 */
void get_touch(int ts_fd, int *x, int *y)
{
    struct input_event buf;
    while (1) {
        read(ts_fd, &buf, sizeof(buf));
        if (buf.type == EV_ABS && buf.code == ABS_X) *x = buf.value;
        if (buf.type == EV_ABS && buf.code == ABS_Y) *y = buf.value;
        if (buf.type == EV_KEY && buf.code == BTN_TOUCH && buf.value == 0)
            return;   /* 松手，返回当前坐标 */
    }
}

/* ========== 2. 显示1024*600的BMP图片 ========== */
void display_bmp(const char *path)
{
    unsigned char hdr[54], *row, r, g, b;
    int x, y, pad;
    FILE *fp = fopen(path, "rb");
    if (!fp) return;

    fread(hdr, 1, 54, fp);                     /* 读 BMP 文件头 */
    int w = *(int *)(hdr + 18), h = *(int *)(hdr + 22);
    int offset = *(int *)(hdr + 10);
    pad = (4 - (w * 3) % 4) % 4;

    row = malloc(w * 3 + pad);
    fseek(fp, offset, SEEK_SET);

    for (y = 0; y < H; y++) {
        int bmp_y = h - 1 - y;                 /* BMP 从下往上存 */
        if (bmp_y >= 0 && bmp_y < h)
            fread(row, 1, w * 3 + pad, fp);
        else
            memset(row, 0, w * 3 + pad);

        unsigned int *fb_row = fb_map + y * W;
        for (x = 0; x < W && x < w; x++) {
            b = row[x * 3 + 0]; g = row[x * 3 + 1]; r = row[x * 3 + 2];
            fb_row[x] = (b << 0) | (g << 8) | (r << 16);
        }
    }
    free(row);
    fclose(fp);
}

/* ========== 主程序 ========== */
int main(int argc, char *argv[])
{
    /* 图片列表（通过命令行传入，默认显示第一张） */
    if (argc < 2) {
        printf("用法: %s 1.bmp 2.bmp 3.bmp ...\n", argv[0]);
        return -1;
    }

    /* 初始化 framebuffer */
    fb_fd = open("/dev/fb0", O_RDWR);
    fb_map = mmap(NULL, W * H * 4, PROT_WRITE, MAP_SHARED, fb_fd, 0);

    /* 初始化触摸屏 */
    int ts_fd = open("/dev/input/event2", O_RDWR);

    /* 显示默认图片（第一张） */
    int idx = 0, total = argc - 1;
    display_bmp(argv[idx + 1]);

    /* 触摸循环 */
    int x, y;
    while (1) {
        get_touch(ts_fd, &x, &y);

        if (x < W / 3) {               /* 左边：上一张 */
            idx = (idx - 1 + total) % total;
            display_bmp(argv[idx + 1]);
        } else if (x > W * 2 / 3) {    /* 右边：下一张 */
            idx = (idx + 1) % total;
            display_bmp(argv[idx + 1]);
        } else {                       /* 中间：退出 */
            break;
        }
    }

    /* 清理 */
    close(ts_fd);
    munmap(fb_map, W * H * 4);
    close(fb_fd);
    return 0;
}


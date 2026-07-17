/*
 * control.c — 人脸识别打卡系统
 *
 * 屏幕分辨率: 1024 x 600
 * 功能:
 *   - 左侧 600x480 实时显示摄像头画面，并叠加人脸检测框
 *   - 右侧四个触摸区域:
 *       上班打卡   (670,100)-(970,180)
 *       下班打卡   (670,220)-(970,300)
 *       录入人脸   (670,340)-(970,420)
 *       查看已录入 (670,460)-(970,540)
 *   - 打卡: 抓取一帧，与 *.bmp 已录入人脸一一比对
 *           任一相似则打印"识别成功"，否则蜂鸣器+LED报警
 *   - 录入: 抓取一帧，检测到有效人脸后提示输入姓名，保存为 姓名.bmp
 *   - 查看: 全屏预览已录入照片，左右滑动切换，上下滑动退出
 *
 * 编译: aarch64-linux-gcc control.c -o final \
 *         -I./rockx-rk1808-Linux/include \
 *         -L./rockx-rk1808-Linux/lib64 -lrockx -lrknn_api \
 *         -L. -lDRMwrap -ldrm
 * 运行: ./final
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <linux/input.h>
#include <linux/videodev2.h>
#include <sys/select.h>
#include <sys/ioctl.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <dirent.h>
#include <time.h>
#include "DRMwrap.h"
#include "rockx.h"

/* ========== 设备路径 ========== */
#define VIDEO_PATH      "/dev/video6"
#define BUZZER_DEV      "/dev/input/event0"

/* ========== LED 路径 ========== */
#define LED_COUNT 4
static const char *LED_BRIGHTNESS[LED_COUNT] = {
    "/sys/devices/platform/leds/leds/led1/brightness",
    "/sys/devices/platform/leds/leds/led2/brightness",
    "/sys/devices/platform/leds/leds/led3/brightness",
    "/sys/devices/platform/leds/leds/led4/brightness",
};

/* ========== 屏幕参数 ========== */
#define SCREEN_W  1024
#define SCREEN_H  600

/* ========== 摄像头画面显示区域 ========== */
#define CAM_DISP_X      0
#define CAM_DISP_Y      60
#define CAM_DISP_W      600
#define CAM_DISP_H      480

/* ========== 摄像头参数 ========== */
#define CAM_W  640
#define CAM_H  480

/* ========== 触摸区域 ========== */
#define AREA_CHECK_IN     1
#define AREA_CHECK_OUT    2
#define AREA_REGISTER     3
#define AREA_VIEW_FACES   4

#define BTN_X1  670
#define BTN_X2  970
#define BTN_Y_CHECK_IN_1  100
#define BTN_Y_CHECK_IN_2  180
#define BTN_Y_CHECK_OUT_1 220
#define BTN_Y_CHECK_OUT_2 300
#define BTN_Y_REGISTER_1  340
#define BTN_Y_REGISTER_2  420
#define BTN_Y_VIEW_1      460
#define BTN_Y_VIEW_2      540

/* ========== 人脸库上限 ========== */
#define MAX_FACES  50
#define FACE_THRESHOLD  1.0f

/* ========== 全局变量 ========== */
static int              drm_fd   = -1;
static struct drmHandle DRM;
static unsigned int *g_screen = NULL;
static unsigned int  ui_bg[SCREEN_W * SCREEN_H];
static time_t        alarm_end_time = 0;

static rockx_handle_t face_det_handle;
static rockx_handle_t face_5landmarks_handle;
static rockx_handle_t face_recognize_handle;

struct cam_buffer {
    void *start;
    unsigned int length;
};
static struct cam_buffer *cam_buffers = NULL;

struct face_db {
    char filename[64];
    rockx_face_feature_t feature;
    int valid;
};
static struct face_db face_db[MAX_FACES];
static int face_count = 0;

/* ========== 前向声明 ========== */
static int  yuyv2rgb_single(int y, int u, int v);
int         yuyv2rgb0(unsigned char *yuv, unsigned char *rgb, unsigned int width, unsigned int height);
int         creat_bmp(unsigned char *rgb, const char *bmp_file);
static int  run_face_recognize(rockx_image_t *in_image, rockx_face_feature_t *out_feature);
static rockx_object_t *get_max_face(rockx_object_array_t *face_array);
static void set_leds(int brightness);
static void send_beep(int enable);
static void alarm_on(void);
static void alarm_off(void);
static int  load_ui_bmp(const char *filename);
static int  display_bmp_fit(const char *filename);
static void view_registered_faces(int fd_touch);
static void draw_max_face_box(unsigned char *rgb_buf);

/* ==========================================================
 *  LED 控制
 * ========================================================== */
static void set_leds(int brightness)
{
    char buf[16];
    int len = snprintf(buf, sizeof(buf), "%d", brightness);
    for (int i = 0; i < LED_COUNT; i++) {
        int fd = open(LED_BRIGHTNESS[i], O_WRONLY);
        if (fd < 0) {
            printf("[LED] 打开 %s 失败: %s\n", LED_BRIGHTNESS[i], strerror(errno));
            continue;
        }
        if (write(fd, buf, len) != len) {
            printf("[LED] 写入 %s 失败: %s\n", LED_BRIGHTNESS[i], strerror(errno));
        }
        close(fd);
    }
}

/* ==========================================================
 *  蜂鸣器控制
 * ========================================================== */
static void send_beep(int enable)
{
    int fd = open(BUZZER_DEV, O_WRONLY);
    if (fd < 0) {
        printf("[蜂鸣器] 打开 %s 失败: %s\n", BUZZER_DEV, strerror(errno));
        return;
    }
    struct input_event ev = {0};
    ev.type  = EV_SND;
    ev.code  = SND_BELL;
    ev.value = enable;
    ssize_t ret = write(fd, &ev, sizeof(ev));
    if (ret != sizeof(ev)) {
        printf("[蜂鸣器] 发送控制事件失败: %s\n", strerror(errno));
    }
    close(fd);
}

static void alarm_on(void)
{
    printf("[报警] 蜂鸣器响 + LED 全亮，持续 2 秒\n");
    set_leds(255);
    send_beep(1);
    alarm_end_time = time(NULL) + 2;
}

static void alarm_off(void)
{
    send_beep(0);
    set_leds(0);
    alarm_end_time = 0;
}

/* ==========================================================
 *  清空屏幕为黑色
 * ========================================================== */
static void clear_screen(void)
{
    /* 与 UI.bmp 背景色 (30,40,60) 保持一致，避免露底时闪黑 */
    for (int i = 0; i < SCREEN_W * SCREEN_H; i++) {
        g_screen[i] = 0x1E283C;
    }
}

/* ==========================================================
 *  加载 UI.bmp 到内存背景缓冲区
 *  要求: 1024x600, 24 位 BMP
 * ========================================================== */
static int load_ui_bmp(const char *filename)
{
    FILE *fp = fopen(filename, "rb");
    if (!fp) {
        printf("[UI] 无法打开 %s: %s\n", filename, strerror(errno));
        return -1;
    }

    unsigned char header[54];
    if (fread(header, 1, 54, fp) != 54) {
        printf("[UI] 读取 BMP 头失败\n");
        fclose(fp);
        return -1;
    }

    if (header[0] != 'B' || header[1] != 'M') {
        printf("[UI] 不是 BMP 文件\n");
        fclose(fp);
        return -1;
    }

    int width      = *(int *)&header[18];
    int height     = *(int *)&header[22];
    int bpp        = *(unsigned short *)&header[28];
    int data_offset = *(int *)&header[10];

    if (width != SCREEN_W || height != SCREEN_H) {
        printf("[UI] 尺寸不匹配: %dx%d, 需要 %dx%d\n",
               width, height, SCREEN_W, SCREEN_H);
        fclose(fp);
        return -1;
    }
    if (bpp != 24) {
        printf("[UI] 仅支持 24 位 BMP, 当前 %d 位\n", bpp);
        fclose(fp);
        return -1;
    }

    fseek(fp, data_offset, SEEK_SET);
    int row_size = ((bpp * width + 31) / 32) * 4;
    unsigned char *row = (unsigned char *)malloc(row_size);
    if (!row) {
        fclose(fp);
        return -1;
    }

    for (int y = height - 1; y >= 0; y--) {
        if (fread(row, 1, row_size, fp) != row_size) {
            printf("[UI] 读取像素行失败\n");
            free(row);
            fclose(fp);
            return -1;
        }
        for (int x = 0; x < width; x++) {
            unsigned char b = row[x * 3 + 0];
            unsigned char g = row[x * 3 + 1];
            unsigned char r = row[x * 3 + 2];
            ui_bg[y * width + x] = (r << 16) | (g << 8) | b;
        }
    }

    free(row);
    fclose(fp);
    printf("[UI] 加载 %s 成功\n", filename);
    return 0;
}

/* ==========================================================
 *  将 640x480 RGB 显示到屏幕指定区域
 * ========================================================== */
static void display_rgb_to_area(unsigned char *rgb, int src_w, int src_h,
                                int dst_x, int dst_y, int dst_w, int dst_h)
{
    int scale_x = src_w * 1000 / dst_w;
    int scale_y = src_h * 1000 / dst_h;

    for (int dy = 0; dy < dst_h; dy++) {
        int src_y = (dy * scale_y) / 1000;
        if (src_y >= src_h) src_y = src_h - 1;
        int screen_y = dst_y + dy;
        if (screen_y < 0 || screen_y >= SCREEN_H) continue;

        for (int dx = 0; dx < dst_w; dx++) {
            int src_x = (dx * scale_x) / 1000;
            if (src_x >= src_w) src_x = src_w - 1;
            int screen_x = dst_x + dx;
            if (screen_x < 0 || screen_x >= SCREEN_W) continue;

            int idx = (src_y * src_w + src_x) * 3;
            unsigned char r = rgb[idx + 0];
            unsigned char g = rgb[idx + 1];
            unsigned char b = rgb[idx + 2];
            g_screen[screen_y * SCREEN_W + screen_x] = (r << 16) | (g << 8) | b;
        }
    }
}

/* ==========================================================
 *  在摄像头显示区域内绘制矩形框
 * ========================================================== */
static void draw_rect_on_screen(int x1, int y1, int x2, int y2,
                                unsigned int color, int thickness)
{
    if (x1 > x2) { int t = x1; x1 = x2; x2 = t; }
    if (y1 > y2) { int t = y1; y1 = y2; y2 = t; }

    if (x1 < CAM_DISP_X) x1 = CAM_DISP_X;
    if (y1 < CAM_DISP_Y) y1 = CAM_DISP_Y;
    if (x2 >= CAM_DISP_X + CAM_DISP_W) x2 = CAM_DISP_X + CAM_DISP_W - 1;
    if (y2 >= CAM_DISP_Y + CAM_DISP_H) y2 = CAM_DISP_Y + CAM_DISP_H - 1;

    if (x2 - x1 < thickness * 2 || y2 - y1 < thickness * 2) return;

    for (int t = 0; t < thickness; t++) {
        for (int x = x1; x <= x2; x++) {
            g_screen[(y1 + t) * SCREEN_W + x] = color;
            g_screen[(y2 - t) * SCREEN_W + x] = color;
        }
        for (int y = y1; y <= y2; y++) {
            g_screen[y * SCREEN_W + x1 + t] = color;
            g_screen[y * SCREEN_W + x2 - t] = color;
        }
    }
}

/* ==========================================================
 *  对当前帧做人脸检测并绘制最大人脸的检测框
 * ========================================================== */
static void draw_max_face_box(unsigned char *rgb_buf)
{
    rockx_image_t img;
    memset(&img, 0, sizeof(rockx_image_t));
    img.data = rgb_buf;
    img.size = CAM_W * CAM_H * 3;
    img.width = CAM_W;
    img.height = CAM_H;
    img.pixel_format = ROCKX_PIXEL_FORMAT_RGB888;
    img.is_prealloc_buf = 1;

    rockx_object_array_t face_array;
    memset(&face_array, 0, sizeof(rockx_object_array_t));
    rockx_ret_t ret = rockx_face_detect(face_det_handle, &img, &face_array, NULL);
    if (ret != ROCKX_RET_SUCCESS) return;

    rockx_object_t *face = get_max_face(&face_array);
    if (face == NULL) return;

    rockx_rect_t *box = &(face->box);
    if (box->left < 0 || box->top < 0 ||
        box->right <= box->left || box->bottom <= box->top ||
        box->right > CAM_W || box->bottom > CAM_H) {
        return;
    }

    int sx1 = CAM_DISP_X + box->left * CAM_DISP_W / CAM_W;
    int sy1 = CAM_DISP_Y + box->top * CAM_DISP_H / CAM_H;
    int sx2 = CAM_DISP_X + box->right * CAM_DISP_W / CAM_W;
    int sy2 = CAM_DISP_Y + box->bottom * CAM_DISP_H / CAM_H;

    draw_rect_on_screen(sx1, sy1, sx2, sy2, 0x0080FF, 2);
}

/* ==========================================================
 *  将任意 24 位 BMP 等比缩放显示到屏幕中央
 * ========================================================== */
static int display_bmp_fit(const char *filename)
{
    FILE *fp = fopen(filename, "rb");
    if (!fp) {
        printf("[BMP] 无法打开 %s: %s\n", filename, strerror(errno));
        return -1;
    }

    unsigned char header[54];
    if (fread(header, 1, 54, fp) != 54) {
        printf("[BMP] 读取头失败\n");
        fclose(fp);
        return -1;
    }
    if (header[0] != 'B' || header[1] != 'M') {
        printf("[BMP] 不是 BMP 文件\n");
        fclose(fp);
        return -1;
    }

    int width       = *(int *)&header[18];
    int height      = *(int *)&header[22];
    int bpp         = *(unsigned short *)&header[28];
    int data_offset = *(int *)&header[10];

    if (bpp != 24 || width <= 0 || height <= 0) {
        printf("[BMP] 仅支持正向 24 位 BMP (%dx%d %dbpp)\n", width, height, bpp);
        fclose(fp);
        return -1;
    }

    int src_w = width;
    int src_h = height;
    int row_size = ((bpp * src_w + 31) / 32) * 4;

    unsigned char *rgb = (unsigned char *)malloc(src_w * src_h * 3);
    unsigned char *row = (unsigned char *)malloc(row_size);
    if (!rgb || !row) {
        free(rgb);
        free(row);
        fclose(fp);
        return -1;
    }

    fseek(fp, data_offset, SEEK_SET);
    /* BMP 行序自下而上，读到 rgb 中变为自上而下的正常顺序 */
    for (int y = 0; y < src_h; y++) {
        if (fread(row, 1, row_size, fp) != row_size) {
            printf("[BMP] 读取像素行失败\n");
            free(rgb);
            free(row);
            fclose(fp);
            return -1;
        }
        memcpy(rgb + y * src_w * 3, row, src_w * 3);
    }

    free(row);
    fclose(fp);

    /* 等比缩放，适配屏幕 */
    int dst_w = (src_w * SCREEN_H) / src_h;
    int dst_h = SCREEN_H;
    if (dst_w > SCREEN_W) {
        dst_w = SCREEN_W;
        dst_h = (src_h * SCREEN_W) / src_w;
    }
    int dst_x = (SCREEN_W - dst_w) / 2;
    int dst_y = (SCREEN_H - dst_h) / 2;

    /* 清黑底 */
    for (int i = 0; i < SCREEN_W * SCREEN_H; i++) {
        g_screen[i] = 0x000000;
    }

    for (int dy = 0; dy < dst_h; dy++) {
        int src_y = (dy * src_h) / dst_h;
        if (src_y >= src_h) src_y = src_h - 1;
        int screen_y = dst_y + dy;
        for (int dx = 0; dx < dst_w; dx++) {
            int src_x = (dx * src_w) / dst_w;
            if (src_x >= src_w) src_x = src_w - 1;
            int screen_x = dst_x + dx;
            int idx = (src_y * src_w + src_x) * 3;
            unsigned char r = rgb[idx + 0];
            unsigned char g = rgb[idx + 1];
            unsigned char b = rgb[idx + 2];
            g_screen[screen_y * SCREEN_W + screen_x] = (r << 16) | (g << 8) | b;
        }
    }

    free(rgb);
    DRMshowUp(drm_fd, &DRM);
    return 0;
}

/* ==========================================================
 *  查看已录入人脸照片：左右滑动切换，上下滑动退出
 * ========================================================== */
static void view_registered_faces(int fd_touch)
{
    alarm_off();

    if (face_count == 0) {
        printf("[查看] 人脸库为空\n");
        return;
    }

    int idx = 0;
    display_bmp_fit(face_db[idx].filename);
    printf("[查看] 进入照片预览，左右滑动切换，上下滑动退出\n");

    int x = 0, y = 0;
    int start_x = 0, start_y = 0;
    int touch_active = 0;
    struct input_event ev;

    while (1) {
        ssize_t n = read(fd_touch, &ev, sizeof(ev));
        if (n != sizeof(ev)) continue;

        if (ev.type == EV_ABS && ev.code == ABS_X) {
            x = ev.value * SCREEN_W / 1024;
        }
        if (ev.type == EV_ABS && ev.code == ABS_Y) {
            y = ev.value * SCREEN_H / 600;
        }

        if (ev.type == EV_KEY && ev.code == BTN_TOUCH) {
            if (ev.value == 1) {
                start_x = x;
                start_y = y;
                touch_active = 1;
            } else if (ev.value == 0 && touch_active) {
                touch_active = 0;
                int dx = x - start_x;
                int dy = y - start_y;

                if (abs(dx) > abs(dy) && abs(dx) > 60) {
                    /* 左右滑动：循环切换 */
                    if (dx > 0) {
                        idx = (idx - 1 + face_count) % face_count;
                    } else {
                        idx = (idx + 1) % face_count;
                    }
                    display_bmp_fit(face_db[idx].filename);
                    printf("[查看] 切换到 %s (%d/%d)\n",
                           face_db[idx].filename, idx + 1, face_count);
                } else if (abs(dy) > abs(dx) && abs(dy) > 60) {
                    /* 上下滑动：退出预览 */
                    printf("[查看] 退出照片预览\n");
                    break;
                }
            }
        }
    }

    /* 恢复主 UI */
    load_ui_bmp("UI.bmp");
    memcpy(g_screen, ui_bg, SCREEN_W * SCREEN_H * sizeof(unsigned int));
    DRMshowUp(drm_fd, &DRM);
}

/* ==========================================================
 *  摄像头初始化
 * ========================================================== */
static int init_video(void)
{
    int fd = open(VIDEO_PATH, O_RDWR, 0);
    if (fd < 0) {
        printf("open device failed.\n");
        return -1;
    }
    printf("open device success.->fd=%d\n", fd);

    struct v4l2_fmtdesc fmtdesc;
    fmtdesc.index = 0;
    fmtdesc.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    while (ioctl(fd, VIDIOC_ENUM_FMT, &fmtdesc) != -1) {
        printf("VIDIOC_ENUM_FMT success.->fmt:%s\n", fmtdesc.description);
        fmtdesc.index++;
    }

    struct v4l2_format fmt;
    memset(&fmt, 0, sizeof(fmt));
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_YUYV;
    fmt.fmt.pix.width   = CAM_W;
    fmt.fmt.pix.height  = CAM_H;
    if (ioctl(fd, VIDIOC_S_FMT, &fmt) == -1) {
        printf("VIDIOC_S_FMT failed.\n");
        close(fd);
        return -1;
    }

    struct v4l2_requestbuffers req;
    req.count = 1;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    req.memory = V4L2_MEMORY_MMAP;
    if (ioctl(fd, VIDIOC_REQBUFS, &req) == -1) {
        printf("VIDIOC_REQBUFS map failed.\n");
        close(fd);
        return -1;
    }

    cam_buffers = (struct cam_buffer *)calloc(req.count, sizeof(*cam_buffers));

    struct v4l2_buffer buf;
    memset(&buf, 0, sizeof(buf));
    buf.index = 0;
    buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    buf.memory = V4L2_MEMORY_MMAP;
    if (ioctl(fd, VIDIOC_QUERYBUF, &buf) == -1) {
        printf("VIDIOC_QUERYBUF failed.\n");
        close(fd);
        return -1;
    }

    cam_buffers[0].length = buf.length;
    cam_buffers[0].start = mmap(NULL, buf.length, PROT_READ | PROT_WRITE,
                                MAP_SHARED, fd, buf.m.offset);
    if (MAP_FAILED == cam_buffers[0].start) {
        printf("memory map failed.\n");
        close(fd);
        return -1;
    }

    if (ioctl(fd, VIDIOC_QBUF, &buf) == -1) {
        printf("VIDIOC_QBUF failed.\n");
        close(fd);
        return -1;
    }

    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(fd, VIDIOC_STREAMON, &type) == -1) {
        printf("VIDIOC_STREAMON failed.\n");
        close(fd);
        return -1;
    }
    printf("VIDIOC_STREAMON success.\n");

    return fd;
}

/* ==========================================================
 *  摄像头抓取一帧 → RGB
 * ========================================================== */
static int grab_frame_rgb(int fd, unsigned char *rgb_buf)
{
    struct v4l2_buffer buf;
    buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    buf.memory = V4L2_MEMORY_MMAP;
    if (ioctl(fd, VIDIOC_DQBUF, &buf) == -1) {
        printf("VIDIOC_DQBUF failed.\n");
        return -1;
    }

    yuyv2rgb0((unsigned char *)cam_buffers[buf.index].start, rgb_buf, CAM_W, CAM_H);

    if (ioctl(fd, VIDIOC_QBUF, &buf) < 0) {
        printf("VIDIOC_QBUF failed.\n");
        return -1;
    }
    return 0;
}

/* ==========================================================
 *  释放摄像头资源
 * ========================================================== */
static void free_video(int fd)
{
    if (cam_buffers) {
        munmap(cam_buffers[0].start, cam_buffers[0].length);
        free(cam_buffers);
        cam_buffers = NULL;
    }
    close(fd);
    printf("Camera released.\n");
}

/* ==========================================================
 *  YUYV → RGB 和 RGB → BMP
 * ========================================================== */
static int yuyv2rgb_single(int y, int u, int v)
{
    unsigned int pixel24 = 0;
    unsigned char *pixel = (unsigned char *)&pixel24;
    int r, g, b;
    int ruv = 1596 * (v - 128);
    int guv = 391  * (u - 128) + 813 * (v - 128);
    int buv = 2018 * (u - 128);

    r = (1164 * (y - 16) + ruv) / 1000;
    g = (1164 * (y - 16) - guv) / 1000;
    b = (1164 * (y - 16) + buv) / 1000;

    if (r > 255) r = 255; if (r < 0) r = 0;
    if (g > 255) g = 255; if (g < 0) g = 0;
    if (b > 255) b = 255; if (b < 0) b = 0;

    pixel[0] = r;
    pixel[1] = g;
    pixel[2] = b;
    return pixel24;
}

int yuyv2rgb0(unsigned char *yuv, unsigned char *rgb,
              unsigned int width, unsigned int height)
{
    unsigned int in, out;
    int y0, u, y1, v;
    unsigned int pixel24;
    unsigned char *pixel = (unsigned char *)&pixel24;
    unsigned int size = width * height * 2;

    for (in = 0, out = 0; in < size; in += 4, out += 6) {
        y0 = yuv[in + 0];
        u  = yuv[in + 1];
        y1 = yuv[in + 2];
        v  = yuv[in + 3];

        pixel24 = yuyv2rgb_single(y0, u, v);
        rgb[out + 0] = pixel[0];
        rgb[out + 1] = pixel[1];
        rgb[out + 2] = pixel[2];

        pixel24 = yuyv2rgb_single(y1, u, v);
        rgb[out + 3] = pixel[0];
        rgb[out + 4] = pixel[1];
        rgb[out + 5] = pixel[2];
    }
    return 0;
}

int creat_bmp(unsigned char *rgb, const char *bmp_file)
{
    char buf[CAM_H][CAM_W][3];
    int width = CAM_W;
    int height = CAM_H;

    unsigned short bfType = 0x4d42;
    unsigned int   bfSize = 2 + 14 + 40 + width * height * 3;
    unsigned int   bfOffBits = 0x36;

    unsigned int   biSize = 40;
    int            biWidth = width;
    int            biHeight = height;
    unsigned short biPlanes = 1;
    unsigned short biBitCount = 24;
    unsigned int   biCompression = 0;

    FILE *file = fopen(bmp_file, "wb");
    if (!file) {
        printf("[BMP] 无法创建文件 %s: %s\n", bmp_file, strerror(errno));
        return -1;
    }

    int i, j, k;
    for (i = height - 1; i >= 0; i--) {
        for (j = 0; j < width; j++) {
            for (k = 2; k >= 0; k--) {
                buf[i][j][k] = *rgb;
                rgb++;
            }
        }
    }

    fwrite(&bfType, sizeof(bfType), 1, file);
    fwrite(&bfSize, sizeof(bfSize), 1, file);
    unsigned int reserved = 0;
    fwrite(&reserved, 4, 1, file);
    fwrite(&bfOffBits, sizeof(bfOffBits), 1, file);
    fwrite(&biSize, sizeof(biSize), 1, file);
    fwrite(&biWidth, sizeof(biWidth), 1, file);
    fwrite(&biHeight, sizeof(biHeight), 1, file);
    fwrite(&biPlanes, sizeof(biPlanes), 1, file);
    fwrite(&biBitCount, sizeof(biBitCount), 1, file);
    fwrite(&biCompression, sizeof(biCompression), 1, file);
    unsigned int zeros = 0;
    for (i = 0; i < 6; i++) fwrite(&zeros, 4, 1, file);
    fwrite(buf, width * height * 3, 1, file);
    fclose(file);
    return 0;
}

/* ==========================================================
 *  RockX 人脸检测辅助
 * ========================================================== */
static rockx_object_t *get_max_face(rockx_object_array_t *face_array)
{
    if (face_array->count == 0) return NULL;
    rockx_object_t *max_face = NULL;
    for (int i = 0; i < face_array->count; i++) {
        rockx_object_t *cur = &(face_array->object[i]);
        if (max_face == NULL) {
            max_face = cur;
            continue;
        }
        int cur_area = (cur->box.right - cur->box.left) *
                       (cur->box.bottom - cur->box.top);
        int max_area = (max_face->box.right - max_face->box.left) *
                       (max_face->box.bottom - max_face->box.top);
        if (cur_area > max_area) max_face = cur;
    }
    return max_face;
}

/* ==========================================================
 *  RockX 提取人脸特征
 * ========================================================== */
static int run_face_recognize(rockx_image_t *in_image,
                              rockx_face_feature_t *out_feature)
{
    rockx_ret_t ret;
    rockx_object_array_t face_array;
    memset(&face_array, 0, sizeof(rockx_object_array_t));

    ret = rockx_face_detect(face_det_handle, in_image, &face_array, NULL);
    if (ret != ROCKX_RET_SUCCESS) {
        printf("rockx_face_detect error %d\n", ret);
        return -1;
    }

    rockx_object_t *max_face = get_max_face(&face_array);
    if (max_face == NULL) {
        printf("未检测到人脸\n");
        return -1;
    }

    rockx_image_t out_img;
    memset(&out_img, 0, sizeof(rockx_image_t));
    ret = rockx_face_align(face_5landmarks_handle, in_image,
                           &(max_face->box), NULL, &out_img);
    if (ret != ROCKX_RET_SUCCESS) {
        printf("rockx_face_align error %d\n", ret);
        return -1;
    }

    ret = rockx_face_recognize(face_recognize_handle, &out_img, out_feature);
    rockx_image_release(&out_img);
    if (ret != ROCKX_RET_SUCCESS) {
        printf("rockx_face_recognize error %d\n", ret);
        return -1;
    }
    return 0;
}

/* ==========================================================
 *  触摸屏设备自动检测
 * ========================================================== */
static int open_touch_device(void)
{
    char path[32];
    int fd = -1;

    printf("[触摸] 扫描输入设备...\n");
    for (int i = 0; i < 6; i++) {
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        fd = open(path, O_RDONLY);
        if (fd < 0) continue;

        char name[256] = {0};
        ioctl(fd, EVIOCGNAME(sizeof(name)), name);
        printf("  event%d: %s\n", i, name);

        uint8_t abs_bits[(ABS_MAX + 7) / 8] = {0};
        if (ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(abs_bits)), abs_bits) >= 0) {
            int has_abs_x = (abs_bits[ABS_X / 8] >> (ABS_X % 8)) & 1;
            int has_abs_y = (abs_bits[ABS_Y / 8] >> (ABS_Y % 8)) & 1;
            if (has_abs_x && has_abs_y) {
                printf("[触摸] 找到触摸设备: %s (%s)\n", path, name);
                return fd;
            }
        }
        close(fd);
    }
    fprintf(stderr, "[触摸] 未找到触摸设备！\n");
    return -1;
}

/* ==========================================================
 *  判断触摸区域
 * ========================================================== */
static int hit_area(int x, int y)
{
    if (x < BTN_X1 || x > BTN_X2) return 0;
    if (y >= BTN_Y_CHECK_IN_1  && y <= BTN_Y_CHECK_IN_2)  return AREA_CHECK_IN;
    if (y >= BTN_Y_CHECK_OUT_1 && y <= BTN_Y_CHECK_OUT_2) return AREA_CHECK_OUT;
    if (y >= BTN_Y_REGISTER_1  && y <= BTN_Y_REGISTER_2)  return AREA_REGISTER;
    if (y >= BTN_Y_VIEW_1      && y <= BTN_Y_VIEW_2)      return AREA_VIEW_FACES;
    return 0;
}

/* ==========================================================
 *  加载已录入人脸库 (*.bmp)
 * ========================================================== */
static int load_face_database(void)
{
    face_count = 0;
    memset(face_db, 0, sizeof(face_db));

    DIR *dir = opendir(".");
    if (!dir) {
        printf("[人脸库] 无法打开当前目录\n");
        return 0;
    }

    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL && face_count < MAX_FACES) {
        const char *name = entry->d_name;
        size_t len = strlen(name);
        if (len < 5 || strcmp(name + len - 4, ".bmp") != 0) continue;

        if (strcmp(name, "UI.bmp") == 0 ||
            strcmp(name, "UI2.bmp") == 0 ||
            strcmp(name, "UI3.bmp") == 0 ||
            strcmp(name, "name_prompt.bmp") == 0 ||
            strcmp(name, "check_tmp.bmp") == 0 ||
            strcmp(name, "register_tmp.bmp") == 0) {
            continue;
        }

        struct stat st;
        if (stat(name, &st) != 0) continue;

        rockx_image_t img;
        memset(&img, 0, sizeof(rockx_image_t));
        if (rockx_image_read(name, &img, 1) != ROCKX_RET_SUCCESS) {
            printf("[人脸库] 读取 %s 失败\n", name);
            continue;
        }

        rockx_face_feature_t feature;
        memset(&feature, 0, sizeof(rockx_face_feature_t));
        if (run_face_recognize(&img, &feature) != 0) {
            printf("[人脸库] %s 未检测到有效人脸，跳过\n", name);
            rockx_image_release(&img);
            continue;
        }

        strncpy(face_db[face_count].filename, name,
                sizeof(face_db[face_count].filename) - 1);
        memcpy(&face_db[face_count].feature, &feature,
               sizeof(rockx_face_feature_t));
        face_db[face_count].valid = 1;
        face_count++;
        printf("[人脸库] 已加载: %s\n", name);
        rockx_image_release(&img);
    }

    closedir(dir);
    printf("[人脸库] 共加载 %d 张人脸\n", face_count);
    return face_count;
}

/* ==========================================================
 *  上下班打卡：抓帧并与所有人脸比对
 * ========================================================== */
static void do_check_in_out(int fd_video, const char *action_name)
{
    printf("\n--- %s ---\n", action_name);
    alarm_off();

    static unsigned char rgb_buf[CAM_W * CAM_H * 3];
    if (grab_frame_rgb(fd_video, rgb_buf) != 0) {
        printf("[%s] 抓帧失败\n", action_name);
        return;
    }

    creat_bmp(rgb_buf, "check_tmp.bmp");

    rockx_image_t cap_image;
    memset(&cap_image, 0, sizeof(rockx_image_t));
    if (rockx_image_read("check_tmp.bmp", &cap_image, 1) != ROCKX_RET_SUCCESS) {
        printf("[%s] 读取临时图片失败\n", action_name);
        return;
    }

    rockx_face_feature_t cap_feature;
    memset(&cap_feature, 0, sizeof(rockx_face_feature_t));
    if (run_face_recognize(&cap_image, &cap_feature) != 0) {
        printf("[%s] 未检测到人脸\n", action_name);
        rockx_image_release(&cap_image);
        return;
    }
    rockx_image_release(&cap_image);

    float min_similarity = 9999.0f;
    int matched_idx = -1;
    for (int i = 0; i < face_count; i++) {
        if (!face_db[i].valid) continue;
        float similarity;
        rockx_face_feature_similarity(&face_db[i].feature, &cap_feature, &similarity);
        printf("[%s] 与 %s 相似度: %f\n", action_name, face_db[i].filename, similarity);
        if (similarity < min_similarity) {
            min_similarity = similarity;
            matched_idx = i;
        }
    }

    if (face_count == 0) {
        printf("[%s] 人脸库为空\n", action_name);
        return;
    }

    if (min_similarity < FACE_THRESHOLD) {
        printf("[%s] ★ 识别成功 (%s, 相似度 %f) ★\n",
               action_name, face_db[matched_idx].filename, min_similarity);
        alarm_off();
    } else {
        printf("[%s] ✗ 识别失败，开启声光报警\n", action_name);
        alarm_on();
    }
}

/* ==========================================================
 *  录入人脸：抓帧、检测到有效人脸后提示输入姓名并保存为 姓名.bmp
 * ========================================================== */
static void do_register_face(int fd_video)
{
    printf("\n--- 录入人脸 ---\n");
    alarm_off();

    static unsigned char rgb_buf[CAM_W * CAM_H * 3];
    if (grab_frame_rgb(fd_video, rgb_buf) != 0) {
        printf("[录入] 抓帧失败\n");
        return;
    }

    /* 先用临时文件提取人脸特征，确认有效后再提示命名 */
    if (creat_bmp(rgb_buf, "register_tmp.bmp") != 0) {
        printf("[录入] 保存临时图片失败\n");
        return;
    }

    rockx_image_t cap_image;
    memset(&cap_image, 0, sizeof(rockx_image_t));
    if (rockx_image_read("register_tmp.bmp", &cap_image, 1) != ROCKX_RET_SUCCESS) {
        printf("[录入] 读取临时图片失败\n");
        return;
    }

    rockx_face_feature_t cap_feature;
    memset(&cap_feature, 0, sizeof(rockx_face_feature_t));
    if (run_face_recognize(&cap_image, &cap_feature) != 0) {
        printf("[录入] 未检测到有效人脸，取消录入\n");
        rockx_image_release(&cap_image);
        return;
    }
    rockx_image_release(&cap_image);

    /* 显示命名提示界面 */
    if (load_ui_bmp("name_prompt.bmp") == 0) {
        memcpy(g_screen, ui_bg, SCREEN_W * SCREEN_H * sizeof(unsigned int));
        DRMshowUp(drm_fd, &DRM);
    }

    printf("正在录入人面，请输入人脸数据姓名：");
    fflush(stdout);

    char name[32];
    if (fgets(name, sizeof(name), stdin) == NULL) {
        printf("[录入] 读取姓名失败，取消录入\n");
        goto restore_ui;
    }
    name[strcspn(name, "\r\n")] = '\0';

    if (strlen(name) == 0) {
        printf("[录入] 姓名为空，取消录入\n");
        goto restore_ui;
    }
    if (strchr(name, '/') != NULL) {
        printf("[录入] 姓名不能包含 '/'\n");
        goto restore_ui;
    }

    char new_file[64];
    snprintf(new_file, sizeof(new_file), "%s.bmp", name);

    if (creat_bmp(rgb_buf, new_file) != 0) {
        printf("[录入] 保存 %s 失败\n", new_file);
        goto restore_ui;
    }

    /* 加载新人脸到内存 */
    if (face_count < MAX_FACES) {
        strncpy(face_db[face_count].filename, new_file,
                sizeof(face_db[face_count].filename) - 1);
        memcpy(&face_db[face_count].feature, &cap_feature,
               sizeof(rockx_face_feature_t));
        face_db[face_count].valid = 1;
        face_count++;
    }

    printf("[录入] 已保存为 %s，当前人脸库共 %d 张\n", new_file, face_count);

restore_ui:
    /* 恢复主 UI */
    load_ui_bmp("UI.bmp");
    memcpy(g_screen, ui_bg, SCREEN_W * SCREEN_H * sizeof(unsigned int));
    DRMshowUp(drm_fd, &DRM);
}

/* ==========================================================
 *  主函数
 * ========================================================== */
int main(void)
{
    int fd_video = -1;
    int fd_touch = -1;

    /* ---- 1. 初始化 DRM 显示 ---- */
    drm_fd = open("/dev/dri/card0", O_RDWR);
    if (drm_fd < 0) {
        perror("打开 /dev/dri/card0 失败");
        return -1;
    }
    DRMinit(drm_fd);
    DRMcreateFB(drm_fd, &DRM);
    g_screen = (unsigned int *)DRM.vaddr;
    clear_screen();
    if (load_ui_bmp("UI.bmp") == 0) {
        memcpy(g_screen, ui_bg, SCREEN_W * SCREEN_H * sizeof(unsigned int));
    }
    DRMshowUp(drm_fd, &DRM);
    printf("[DRM] 显示初始化完成\n");

    /* ---- 2. 初始化摄像头 ---- */
    fd_video = init_video();
    if (fd_video < 0) {
        printf("摄像头初始化失败\n");
        goto cleanup_drm;
    }

    /* ---- 3. 打开触摸屏 ---- */
    fd_touch = open_touch_device();
    if (fd_touch < 0) {
        fprintf(stderr, "无法打开触摸设备\n");
        goto cleanup_video;
    }

    /* ---- 4. 初始化 RockX ---- */
    rockx_ret_t ret;
    ret = rockx_create(&face_det_handle, ROCKX_MODULE_FACE_DETECTION, NULL, 0);
    if (ret != ROCKX_RET_SUCCESS) {
        printf("init ROCKX_MODULE_FACE_DETECTION error %d\n", ret);
        goto cleanup_touch;
    }
    ret = rockx_create(&face_5landmarks_handle, ROCKX_MODULE_FACE_LANDMARK_5, NULL, 0);
    if (ret != ROCKX_RET_SUCCESS) {
        printf("init ROCKX_MODULE_FACE_LANDMARK_5 error %d\n", ret);
        goto cleanup_rockx;
    }
    ret = rockx_create(&face_recognize_handle, ROCKX_MODULE_FACE_RECOGNIZE, NULL, 0);
    if (ret != ROCKX_RET_SUCCESS) {
        printf("init ROCKX_MODULE_FACE_RECOGNIZE error %d\n", ret);
        goto cleanup_rockx;
    }
    printf("[RockX] 三个模型初始化完成\n");

    /* ---- 5. 加载已录入人脸库 ---- */
    load_face_database();

    /* ---- 6. 打印信息 ---- */
    printf("====== 人脸识别打卡系统 ======\n");
    printf("屏幕分辨率: %d x %d\n", SCREEN_W, SCREEN_H);
    printf("摄像头画面: (%d,%d) %dx%d\n", CAM_DISP_X, CAM_DISP_Y, CAM_DISP_W, CAM_DISP_H);
    printf("人脸库数量: %d\n", face_count);
    printf("相似度阈值: < %.1f 为匹配成功\n", FACE_THRESHOLD);
    printf("==============================\n");
    printf("点击右侧区域：上班打卡 / 下班打卡 / 录入人脸 / 查看已录入\n\n");
    fflush(stdout);

    /* ---- 7. 主循环 ---- */
    struct input_event ev;
    int x = 0, y = 0;
    static unsigned char rgb_buf[CAM_W * CAM_H * 3];

    while (1) {
        /* 报警超时自动关闭 */
        if (alarm_end_time != 0 && time(NULL) >= alarm_end_time) {
            alarm_off();
        }

        /* 持续刷新摄像头画面 */
        if (grab_frame_rgb(fd_video, rgb_buf) == 0) {
            /* 只更新左侧摄像头区域，右侧 UI 保持不变 */
            display_rgb_to_area(rgb_buf, CAM_W, CAM_H,
                                CAM_DISP_X, CAM_DISP_Y, CAM_DISP_W, CAM_DISP_H);
            /* 绘制最大人脸的检测框 */
            draw_max_face_box(rgb_buf);
            DRMshowUp(drm_fd, &DRM);
        }

        /* 非阻塞检测触摸 */
        fd_set rfds;
        struct timeval tv;
        FD_ZERO(&rfds);
        FD_SET(fd_touch, &rfds);
        tv.tv_sec  = 0;
        tv.tv_usec = 0;

        int sel = select(fd_touch + 1, &rfds, NULL, NULL, &tv);
        if (sel > 0) {
            ssize_t n = read(fd_touch, &ev, sizeof(ev));
            if (n == sizeof(ev)) {
                if (ev.type == EV_ABS && ev.code == ABS_X) {
                    x = ev.value * SCREEN_W / 1024;
                }
                if (ev.type == EV_ABS && ev.code == ABS_Y) {
                    y = ev.value * SCREEN_H / 600;
                }
                if (ev.type == EV_KEY && ev.code == BTN_TOUCH && ev.value == 0) {
                    int area = hit_area(x, y);
                    printf("触摸: (%d, %d) -> ", x, y);
                    switch (area) {
                        case AREA_CHECK_IN:
                            printf("[上班打卡]\n");
                            do_check_in_out(fd_video, "上班打卡");
                            break;
                        case AREA_CHECK_OUT:
                            printf("[下班打卡]\n");
                            do_check_in_out(fd_video, "下班打卡");
                            break;
                        case AREA_REGISTER:
                            printf("[录入人脸]\n");
                            do_register_face(fd_video);
                            break;
                        case AREA_VIEW_FACES:
                            printf("[查看已录入]\n");
                            view_registered_faces(fd_touch);
                            break;
                        default:
                            printf("未命中功能区\n");
                            break;
                    }
                    fflush(stdout);
                }
            }
        }
    }

    /* 清理 */
    close(fd_touch);
    free_video(fd_video);

cleanup_rockx:
    rockx_destroy(face_recognize_handle);
    rockx_destroy(face_5landmarks_handle);
    rockx_destroy(face_det_handle);
cleanup_touch:
    close(fd_touch);
cleanup_video:
    free_video(fd_video);
cleanup_drm:
    DRMfreeResources(drm_fd, &DRM);
    close(drm_fd);
    return 0;
}

/*
 * control.c — 人脸识别打卡系统
 *
 * 屏幕分辨率: 1024 x 600
 * 功能:
 *   - 左侧 600x480 实时显示摄像头画面
 *   - 右侧三个触摸区域:
 *       上班打卡 (650,100)-(950,180)
 *       下班打卡 (650,250)-(950,330)
 *       录入人脸 (650,400)-(950,480)
 *   - 打卡: 抓取一帧，与 1.bmp 2.bmp ... 已录入人脸一一比对
 *           任一相似则打印"识别成功"，否则蜂鸣器+LED报警
 *   - 录入: 抓取一帧，检测到人脸后保存为 (N+1).bmp
 *
 * 编译: aarch64-linux-gcc control.c -o control \
 *         -I../rockx-rk1808-Linux/include \
 *         -L../rockx-rk1808-Linux/lib64 -lrockx -lrknn_api \
 *         -L. -lDRMwrap -ldrm
 * 运行: ./control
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
    "/sys/devices/platform/leds/led4/brightness",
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
#define AREA_CHECK_IN   1
#define AREA_CHECK_OUT  2
#define AREA_REGISTER   3

#define BTN_X1  650
#define BTN_X2  950
#define BTN_Y_CHECK_IN_1  100
#define BTN_Y_CHECK_IN_2  180
#define BTN_Y_CHECK_OUT_1 250
#define BTN_Y_CHECK_OUT_2 330
#define BTN_Y_REGISTER_1  400
#define BTN_Y_REGISTER_2  480

/* ========== 人脸库上限 ========== */
#define MAX_FACES  50
#define FACE_THRESHOLD  1.0f

/* ========== 全局变量 ========== */
static int              drm_fd   = -1;
static struct drmHandle DRM;
static unsigned int    *g_screen = NULL;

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
static void set_leds(int brightness);
static void send_beep(int enable);
static void alarm_on(void);
static void alarm_off(void);

/* ==========================================================
 *  LED 控制
 * ========================================================== */
static void set_leds(int brightness)
{
    char buf[16];
    int len = snprintf(buf, sizeof(buf), "%d", brightness);
    for (int i = 0; i < LED_COUNT; i++) {
        int fd = open(LED_BRIGHTNESS[i], O_WRONLY);
        if (fd < 0) continue;
        write(fd, buf, len);
        close(fd);
    }
}

/* ==========================================================
 *  蜂鸣器控制
 * ========================================================== */
static void send_beep(int enable)
{
    int fd = open(BUZZER_DEV, O_WRONLY);
    if (fd < 0) return;
    struct input_event ev = {0};
    ev.type  = EV_SND;
    ev.code  = SND_BELL;
    ev.value = enable;
    write(fd, &ev, sizeof(ev));
    close(fd);
}

static void alarm_on(void)
{
    set_leds(255);
    send_beep(1);
}

static void alarm_off(void)
{
    send_beep(0);
    set_leds(0);
}

/* ==========================================================
 *  清空屏幕为黑色
 * ========================================================== */
static void clear_screen(void)
{
    for (int i = 0; i < SCREEN_W * SCREEN_H; i++) {
        g_screen[i] = 0x000000;
    }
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
        printf("Could not write file\n");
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
    return 0;
}

/* ==========================================================
 *  加载已录入人脸库 (1.bmp, 2.bmp, ...)
 * ========================================================== */
static int load_face_database(void)
{
    face_count = 0;
    memset(face_db, 0, sizeof(face_db));

    for (int i = 1; i <= MAX_FACES; i++) {
        char path[64];
        snprintf(path, sizeof(path), "%d.bmp", i);

        struct stat st;
        if (stat(path, &st) != 0) continue;

        rockx_image_t img;
        memset(&img, 0, sizeof(rockx_image_t));
        if (rockx_image_read(path, &img, 1) != ROCKX_RET_SUCCESS) {
            printf("[人脸库] 读取 %s 失败\n", path);
            continue;
        }

        rockx_face_feature_t feature;
        memset(&feature, 0, sizeof(rockx_face_feature_t));
        if (run_face_recognize(&img, &feature) != 0) {
            printf("[人脸库] %s 未检测到有效人脸，跳过\n", path);
            rockx_image_release(&img);
            continue;
        }

        strncpy(face_db[face_count].filename, path, sizeof(face_db[face_count].filename) - 1);
        memcpy(&face_db[face_count].feature, &feature, sizeof(rockx_face_feature_t));
        face_db[face_count].valid = 1;
        face_count++;
        printf("[人脸库] 已加载: %s\n", path);
        rockx_image_release(&img);
    }

    printf("[人脸库] 共加载 %d 张人脸\n", face_count);
    return face_count;
}

/* ==========================================================
 *  获取下一个可用人脸编号
 * ========================================================== */
static int get_next_face_id(void)
{
    int max_id = 0;
    DIR *dir = opendir(".");
    if (!dir) return 1;

    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        int id = 0;
        if (sscanf(entry->d_name, "%d.bmp", &id) == 1) {
            if (id > max_id) max_id = id;
        }
    }
    closedir(dir);
    return max_id + 1;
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

    char tmp_file[] = "/tmp/check_tmp.bmp";
    creat_bmp(rgb_buf, tmp_file);

    rockx_image_t cap_image;
    memset(&cap_image, 0, sizeof(rockx_image_t));
    if (rockx_image_read(tmp_file, &cap_image, 1) != ROCKX_RET_SUCCESS) {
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
 *  录入人脸：抓帧并保存为 (N+1).bmp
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

    char tmp_file[] = "/tmp/reg_tmp.bmp";
    creat_bmp(rgb_buf, tmp_file);

    rockx_image_t cap_image;
    memset(&cap_image, 0, sizeof(rockx_image_t));
    if (rockx_image_read(tmp_file, &cap_image, 1) != ROCKX_RET_SUCCESS) {
        printf("[录入] 读取临时图片失败\n");
        return;
    }

    rockx_face_feature_t cap_feature;
    memset(&cap_feature, 0, sizeof(rockx_face_feature_t));
    if (run_face_recognize(&cap_image, &cap_feature) != 0) {
        printf("[录入] 未检测到有效人脸，保存失败\n");
        rockx_image_release(&cap_image);
        return;
    }
    rockx_image_release(&cap_image);

    int new_id = get_next_face_id();
    char new_file[64];
    snprintf(new_file, sizeof(new_file), "%d.bmp", new_id);

    if (rename(tmp_file, new_file) != 0) {
        printf("[录入] 重命名失败: %s\n", strerror(errno));
        return;
    }

    /* 加载新人脸到内存 */
    if (face_count < MAX_FACES) {
        rockx_image_t img;
        memset(&img, 0, sizeof(rockx_image_t));
        if (rockx_image_read(new_file, &img, 1) == ROCKX_RET_SUCCESS) {
            rockx_face_feature_t feature;
            memset(&feature, 0, sizeof(rockx_face_feature_t));
            if (run_face_recognize(&img, &feature) == 0) {
                strncpy(face_db[face_count].filename, new_file,
                        sizeof(face_db[face_count].filename) - 1);
                memcpy(&face_db[face_count].feature, &feature,
                       sizeof(rockx_face_feature_t));
                face_db[face_count].valid = 1;
                face_count++;
            }
            rockx_image_release(&img);
        }
    }

    printf("[录入] 已保存为 %s，当前人脸库共 %d 张\n", new_file, face_count);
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
    printf("点击右侧区域：上班打卡 / 下班打卡 / 录入人脸\n\n");
    fflush(stdout);

    /* ---- 7. 主循环 ---- */
    struct input_event ev;
    int x = 0, y = 0;
    static unsigned char rgb_buf[CAM_W * CAM_H * 3];

    while (1) {
        /* 持续刷新摄像头画面 */
        if (grab_frame_rgb(fd_video, rgb_buf) == 0) {
            display_rgb_to_area(rgb_buf, CAM_W, CAM_H,
                                CAM_DISP_X, CAM_DISP_Y, CAM_DISP_W, CAM_DISP_H);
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

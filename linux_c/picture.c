// DRM刷新全屏颜色
#include <stdio.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
#include "DRMwrap.h"

// 缓冲区
char bmp_buf[1024 * 600 * 3] = {0};

int get_bmp_color(char *bmp_name)
{
    int bmp_fb = open(bmp_name, O_RDONLY);
    if (bmp_fb == -1)
    {
        perror("open bmp file error");
        return -1;
    }

    //偏移54字节数据
    lseek(bmp_fb,54,SEEK_SET);

    // 读取像素数据
    read(bmp_fb, bmp_buf, sizeof(bmp_buf));
    close(bmp_fb);
    return 0;
}

struct drmHandle DRM;

int main()
{
    int fb = open("/dev/dri/card0", O_RDWR);
    if (fb == -1)
    {
        perror("open card0 error");
        return -1;
    }
    //初始化drm设备
    DRMinit(fb);
    //创建虚拟屏幕,和LCD显示屏绑定
    DRMcreateFB(fb, &DRM);
    //获取显示屏的地址
    unsigned int *share =(unsigned int *) DRM.vaddr;
    //读取图片数据
    char pic[4][10]={"wyl","lh","zyq","zx"};
    char path_buf[64]; // 缓冲区，足够存路径

    sprintf(path_buf, "photo/%s.bmp", pic[1]);
    // 传入完整路径
    get_bmp_color(path_buf);

    int i = 0;
    // 上下翻转 + BGR 转 RGB 
    for (int y = 0; y < 600; y++)
    {
        for (int x = 0; x < 1024; x++)
        {
            // BMP 格式：B G R
            unsigned char b = bmp_buf[i++];
            unsigned char g = bmp_buf[i++];
            unsigned char r = bmp_buf[i++];

            // DRM 32bit 颜色：0x00RRGGBB
            unsigned int color = (r << 16) | (g << 8) | b;

            
            share[(599-y) * 1024 + x] = color;
        }
    }

    // 刷屏
    while (1)
    {
        DRMshowUp(fb, &DRM);
    }
    //释放虚拟屏幕空间
    DRMfreeResources(fb, &DRM);
    close(fb);
    return 0;
}
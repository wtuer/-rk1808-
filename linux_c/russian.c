// DRM刷新全屏颜色 - 俄罗斯国旗
#include <stdio.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
#include "DRMwrap.h"

// 需要创建一个DRM结构体
struct drmHandle DRM;

int main()
{
    // 1、打开文件
    int fb = open("/dev/dri/card0", O_RDWR);
    if (fb == -1)
    {
        perror("open file error");
        return -1;
    }
    // 2、对DRM进行初始化
    DRMinit(fb);
    // 3、创建一个虚拟屏幕并将DRM与这个虚拟屏幕进行绑定
    DRMcreateFB(fb, &DRM);
    // 4、获取一下虚拟屏幕的显存地址,share就相当于我们文件IO创建的数组
    int *share = (int *)DRM.vaddr;

    // 5、写入俄罗斯国旗颜色数据（白-蓝-红 三条横带，每条200像素高）
    // 定义三色：白、蓝、红
    int white = 0xFFFFFF;
    int blue  = 0x0039A6;
    int red   = 0xD52B1E;

    for (int x = 0; x < 1024; x++)
    {
        for (int y = 0; y < 600; y++)
        {
            int pos = 1024 * y + x;
            if (y < 200)
                share[pos] = white;   // 上：白色
            else if (y < 400)
                share[pos] = blue;    // 中：蓝色
            else
                share[pos] = red;     // 下：红色
        }
    }

    // 6、利用函数展示
    while (1)
    {
        DRMshowUp(fb, &DRM);
    }
    DRMfreeResources(fb, &DRM);
    close(fb);
    return 0;
}

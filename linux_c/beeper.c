/*---------------------------------------
*功能描述:  控制 /sys/devices/platform/beeper/input/input0/event0 蜂鸣器
*适配设备:  /dev/input/event0
---------------------------------------*/
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <string.h>
#include <linux/input.h>

// 固定路径：对应你的 event0 设备
#define BEEP_DEV "/dev/input/event0"

// 发送蜂鸣事件（核心函数）
int send_beep(int enable)
{
    int fd = open(BEEP_DEV, O_WRONLY);
    if (fd < 0)
    {
        perror("打开蜂鸣器设备失败");
        return -1;
    }

    // 构造input事件（EV_SND=声音事件，SND_BELL=蜂鸣器）
    struct input_event ev = {0};
    ev.type = EV_SND;          // 事件类型：声音
    ev.code = SND_BELL;        // 事件码：蜂鸣器
    ev.value = enable;         // 1=响，0=停

    // 发送事件
    ssize_t ret = write(fd, &ev, sizeof(ev));
    close(fd);

    if (ret != sizeof(ev))
    {
        printf("蜂鸣器控制指令发送失败\n");
        return -1;
    }
    return 0;
}

int main()
{
    int choice;
    printf("================ 蜂鸣器控制程序 ================\n");
    printf("* 适配路径：/sys/devices/platform/beeper/input/input0/event0 *\n");
    printf("* 1: 响1声    2: 响3声(间隔500ms)    3: 持续响2秒       *\n");
    printf("* 4: 持续响5秒    0: 退出程序                          *\n");
    printf("===================================================\n");

    while (1)
    {
        printf("\n请输入指令(0-4)：");
        // 处理非数字输入
        if (scanf("%d", &choice) != 1)
        {
            while (getchar() != '\n'); // 清空输入缓冲区
            printf("输入错误！请输入0-4的数字\n");
            continue;
        }

        switch (choice)
        {
            case 1:
                send_beep(1);  // 响
                usleep(200000); // 持续200ms
                send_beep(0);  // 停
                printf("蜂鸣器响1声✅\n");
                break;

            case 2:
                printf("蜂鸣器响3声...\n");
                for (int i=0; i<3; i++)
                {
                    send_beep(1);
                    usleep(200000);
                    send_beep(0);
                    if (i<2) usleep(500000); // 间隔500ms
                }
                printf("蜂鸣器响3声完成\n");
                break;

            case 3:
                printf("蜂鸣器持续响2秒...\n");
                send_beep(1);
                sleep(2);
                send_beep(0);
                printf("蜂鸣器已停止\n");
                break;

            case 4:
                printf("蜂鸣器持续响5秒...\n");
                send_beep(1);
                sleep(5);
                send_beep(0);
                printf("蜂鸣器已停止\n");
                break;

            case 0:
                send_beep(0); // 退出前确保关闭
                printf("程序退出\n");
                return 0;

            default:
                printf("无效指令！请输入0-4的数字\n");
                break;
        }
    }
    return 0;
}
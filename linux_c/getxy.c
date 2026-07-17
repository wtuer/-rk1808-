#include <stdio.h>
#include <linux/input.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
int main(int argc, char const *argv[])
{
    // 1. 打开文件
    int fd = open("/dev/input/event2", O_RDWR);
    if (fd == -1)
    {
        printf("open input error\n");
        return -1;
    }
    
    // 2. 读取文件内的数据
    struct input_event buf;
    // 坐标事件
    // 蓝色框的范围：800*480
    // 黑色框的范围：1024*600
    // 黑色框的同学要记得等比例缩小到800*480
    int x,y;
    while(1)
    {
        read(fd, &buf, sizeof(buf));
        if (buf.type==EV_ABS && buf.code==ABS_X)
        {
            x = buf.value;
            x = x*800/1024;	// 黑色框才需要这行代码	
        }
        if (buf.type==EV_ABS && buf.code==ABS_Y)
        {
            y = buf.value;
            y = y*480/600;	// 黑色框才需要这行代码	
        }
        if (buf.type==EV_KEY && buf.code==BTN_TOUCH && buf.value==0)
        {
            printf("松开手:%d, %d\n", x, y);			
        }
    
    }
    
    // 3. 关闭文件
    close(fd);
    return 0;
}
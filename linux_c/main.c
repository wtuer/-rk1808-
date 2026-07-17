#include <stdio.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>   // read/write/lseek/close
#include <fcntl.h>    // open函数、文件打开标志
#include <string.h>

int main()
{
    // 定义文件描述符
    int fd;
    // 打开文件
    fd = open("1.txt", O_RDWR | O_TRUNC);

    int fda = open("2.txt", O_RDWR | O_TRUNC);

    if (fd == -1)
    {
        printf("打开文件出错\n");
        return 0;
    }
    else
    {
        printf("产生了新的文件描述符：%d\n", fd);
    }

    ssize_t write_val;
    write_val = write(fd, "王余磊\n2326010418", strlen("王余磊\n2326010418"));

    if (write_val == -1)
    {
        printf("写入失败");
        return 0;
    }
    else
    {
        printf("成功写入%d字节数据\n", (int)write_val);
    }

    // while(1){
    //     write(fd,"hello",strlen("hello"));
    //     sleep(1);
    // }

    //偏移文件光标
    lseek(fd,0,SEEK_SET);

    char read_buf[512]={0};

    ssize_t read_val;

    read_val=read(fd,read_buf,sizeof(read_buf));
    if(read_val<0){
        printf("读取失败\n");
        return -3;
    }else{
        printf("成功读取到%d数据\n",(int)read_val);
    }
    printf("数据内容为\n%s\n",read_buf);

    close(fd);

    return 0;
}


#include <stdio.h>
#include <errno.h>
#include <linux/fb.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <sys/types.h>
#include <unistd.h>
#include <string.h>
#include <stdlib.h>
#include "DRMwrap.h"
#include "rockx.h"


// DRM设备操作结构体
struct drmHandle drm;


int  show_bmp(const char *pathname,struct drmHandle *drm,int lcd)
{
		
    //指向缓存
	unsigned int *lcd_p = (unsigned int *)drm->vaddr;	
	
	//打开bmp图片
    int  bmp_fd = open(pathname,O_RDWR);
		if(bmp_fd < 0)
		{
			printf("open fail %s\n",pathname);
			return 0;
		}
	
	//读取 54个自己头数据 
	char head[54]; 
	read(bmp_fd,head,54);
	
	
	unsigned int color[480][640]={0}; 
	unsigned char buf[480*640*3]={0}; 
	read(bmp_fd,buf,sizeof(buf));
	
	
	unsigned char *p = buf;
	
	for(int y=0;y<480;y++)
	{
		for(int x=0;x<640;x++)
		{
			unsigned char b = *p++;
			unsigned char g = *p++; 
			unsigned char r = *p++;
			unsigned char a = 0; 
			
			color[y][x] =  a << 24 |  r << 16 | g << 8 | b;	
		}
	 }
	
	//显示图像
	for(int y=0;y<480;y++)
	{
		for(int x=0;x<640;x++)
		{
			  *(lcd_p +y*drm->width+x) = color[y][x];
		}
	}

    // 更新 DRM 设备画面
    DRMshowUp(lcd,drm);
	
	//关闭图片文件
	close(bmp_fd);
 
}

// 人脸相关 rockx 句柄
rockx_handle_t face_det_handle;
rockx_handle_t face_5landmarks_handle;
rockx_handle_t face_recognize_handle;

//获取最大的人面框图 
rockx_object_t *get_max_face(rockx_object_array_t *face_array) {
    if (face_array->count == 0) {
        return NULL;
    }
    rockx_object_t *max_face = NULL;
    int i;
    for (i = 0; i < face_array->count; i++) {
        rockx_object_t *cur_face = &(face_array->object[i]);
        if (max_face == NULL) {
            max_face = cur_face;
            continue;
        }
        int cur_face_box_area = (cur_face->box.right - cur_face->box.left) * (cur_face->box.bottom - cur_face->box.top);
        int max_face_box_area = (max_face->box.right - max_face->box.left) * (max_face->box.bottom - max_face->box.top);
        if (cur_face_box_area > max_face_box_area) {
            max_face = cur_face;
        }
    }
    printf("get_max_face %d\n", i-1);
    return max_face;
}

//获取人面的特征值 
int run_face_recognize(rockx_image_t *in_image, rockx_face_feature_t *out_feature) {
    rockx_ret_t ret;

    /*************** FACE Detect ***************/
    rockx_object_array_t face_array;
    memset(&face_array, 0, sizeof(rockx_object_array_t));

    ret = rockx_face_detect(face_det_handle, in_image, &face_array, NULL);
    if (ret != ROCKX_RET_SUCCESS) {
        printf("rockx_face_detect error %d\n", ret);
        return -1;
    }

    for (int i = 0; i < face_array.count; i++) {
        int left = face_array.object[i].box.left;
        int top = face_array.object[i].box.top;
        int right = face_array.object[i].box.right;
        int bottom = face_array.object[i].box.bottom;
        float score = face_array.object[i].score;          
        printf("%d box=(%d %d %d %d) score=%f\n", i, left, top, right, bottom, score);
    }

    rockx_object_t* max_face = get_max_face(&face_array);
    if (max_face == NULL) {
        printf("error no face detected\n");
        return -1;
    }

    rockx_image_t out_img;
    memset(&out_img, 0, sizeof(rockx_image_t));
    ret = rockx_face_align(face_5landmarks_handle, in_image, &(max_face->box), NULL, &out_img);
    if (ret != ROCKX_RET_SUCCESS) {
        return -1;
    }

    rockx_face_recognize(face_recognize_handle, &out_img, out_feature);

    rockx_image_release(&out_img);

    return 0;
}

int  init_video(); 
int  get_bmp(int fd);
void free_video(int fd);

int main()
{
    rockx_ret_t ret;

    // 打开 DRM 设备
    int lcd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);

    // 初始化 DRM 设备
    DRMinit(lcd);

    // 为显示屏添加一个FrameBuffer显存，并获取显示屏的分辨率、显存入口和色深等信息
    DRMcreateFB(lcd, &drm);
    int bpp = drm.pitch / drm.width * 8;
    printf("显示器尺寸: %d×%d\n", drm.width, drm.height);
    printf("色深: %u字节\n", bpp/8);

    // 创建 rockx 人脸模块句柄
    ret = rockx_create(&face_det_handle, ROCKX_MODULE_FACE_DETECTION, NULL, 0);
    if (ret != ROCKX_RET_SUCCESS) {
        printf("init rockx module ROCKX_MODULE_FACE_DETECTION error %d\n", ret);
        return -1;
    }

    ret = rockx_create(&face_5landmarks_handle, ROCKX_MODULE_FACE_LANDMARK_5, NULL, 0);
    if (ret != ROCKX_RET_SUCCESS) {
        printf("init rockx module ROCKX_MODULE_FACE_LANDMARK_5 error %d\n", ret);
        return -1;
    }

    ret = rockx_create(&face_recognize_handle, ROCKX_MODULE_FACE_RECOGNIZE, NULL, 0);
    if (ret != ROCKX_RET_SUCCESS) {
        printf("init rockx module ROCKX_MODULE_FACE_RECOGNIZE error %d\n", ret);
        return -1;
    }

    // 读取参考图片 my.bmp，并提取人脸特征
    rockx_image_t ref_image;
    memset(&ref_image, 0, sizeof(rockx_image_t));
    ret = rockx_image_read("my.bmp", &ref_image, 1);
    if (ret != ROCKX_RET_SUCCESS) {
        printf("rockx_image_read my.bmp error %d\n", ret);
        return -1;
    }

    rockx_face_feature_t ref_feature;
    memset(&ref_feature, 0, sizeof(rockx_face_feature_t));
    if (run_face_recognize(&ref_image, &ref_feature) != 0) {
        printf("reference image face recognize failed\n");
        rockx_image_release(&ref_image);
        return -1;
    }
    printf("reference feature extracted\n");

    //初始化摄像头 
    int fd = init_video();
    if (fd < 0) {
        printf("init video failed\n");
        rockx_image_release(&ref_image);
        return -1;
    }

    // 截取单帧并保存为 0.bmp
    get_bmp(fd);

    // 读取摄像头捕获的 0.bmp，并提取人脸特征
    rockx_image_t cap_image;
    memset(&cap_image, 0, sizeof(rockx_image_t));
    ret = rockx_image_read("0.bmp", &cap_image, 1);
    if (ret != ROCKX_RET_SUCCESS) {
        printf("rockx_image_read 0.bmp error %d\n", ret);
        free_video(fd);
        rockx_image_release(&ref_image);
        return -1;
    }

    rockx_face_feature_t cap_feature;
    memset(&cap_feature, 0, sizeof(rockx_face_feature_t));
    int recognize_ret = run_face_recognize(&cap_image, &cap_feature);

    if (recognize_ret == 0) {
        float similarity;
        rockx_face_feature_similarity(&ref_feature, &cap_feature, &similarity);
        printf("similarity is %f\n", similarity);

        // 相似度越小越相似，小于 1.0 认为对比成功
        if (similarity < 1.0) {
            printf("对比成功\n");
        } else {
            printf("对比失败\n");
        }
    } else {
        printf("对比失败\n");
    }

    // 在 LCD 上显示捕获的帧
    show_bmp("0.bmp", &drm, lcd);

    // 释放资源
    rockx_image_release(&cap_image);
    rockx_image_release(&ref_image);
    free_video(fd);
    rockx_destroy(face_det_handle);
    rockx_destroy(face_5landmarks_handle);
    rockx_destroy(face_recognize_handle);

    // 释放 DRM 设备相关资源
    DRMfreeResources(lcd, &drm);

    return 0;
}

/****************************************************************************
*
*    Copyright (c) 2017 - 2019 by Rockchip Corp.  All rights reserved.
*
*    The material in this file is confidential and contains trade secrets
*    of Rockchip Corporation. This is proprietary information owned by
*    Rockchip Corporation. No part of this work may be disclosed,
*    reproduced, copied, transmitted, or used in any way for any purpose,
*    without the express written permission of Rockchip Corporation.
*
*****************************************************************************/
#include <stdio.h>
#include <memory.h>
#include <sys/time.h>
#include <stdlib.h>
//瑞芯微官方SDK 头文件 
#include "rockx.h"


//定了人面三大模块的句柄 
rockx_handle_t face_det_handle;
rockx_handle_t face_5landmarks_handle;
rockx_handle_t face_recognize_handle;

//获取最大的人面框图 
rockx_object_t *get_max_face(rockx_object_array_t *face_array) {
    if (face_array->count == 0) {
        return NULL;
    }
    //定义一个最大面积人脸元素的指针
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
    // 将图片中的所有人像存入数组
    rockx_object_array_t face_array;
    memset(&face_array, 0, sizeof(rockx_object_array_t));

    // detect face  判断是否存入成功
    ret = rockx_face_detect(face_det_handle, in_image, &face_array, NULL);
    if (ret != ROCKX_RET_SUCCESS) {
        printf("rockx_face_detect error %d\n", ret);
        return -1;
    }

    // process result 所有的结果进行打印    每个人脸对象包含位置信息(left, top, right, bottom)和置信度
    for (int i = 0; i < face_array.count; i++) {
        int left = face_array.object[i].box.left;
        int top = face_array.object[i].box.top;
        int right = face_array.object[i].box.right;
        int bottom = face_array.object[i].box.bottom;
        float score = face_array.object[i].score;          
        printf("%d box=(%d %d %d %d) score=%f\n", i, left, top, right, bottom, score);
    }

    // Get max face  获取最大的人面框图    每个人脸对象的所占面积最大的一个
    rockx_object_t* max_face = get_max_face(&face_array);
    if (max_face == NULL) {
        printf("error no face detected\n");
        return -1;
    }

    // Face Align  根据面积最大的人脸对象进行定位    
    //在原始图片中进行定位，定位之后生成一个标准化人像存储在out_img中
    rockx_image_t out_img;
    memset(&out_img, 0, sizeof(rockx_image_t));
    ret = rockx_face_align(face_5landmarks_handle, in_image, &(max_face->box), NULL, &out_img);
    if (ret != ROCKX_RET_SUCCESS) {
        return -1;
    }

    // Face Recognition  提取人脸中的特征值，存放到out_feature
    rockx_face_recognize(face_recognize_handle, &out_img, out_feature);

    // Release Aligned Image  释放资源
    rockx_image_release(&out_img);

    return 0;
}

int main(int argc, char** argv) 
{

    rockx_ret_t ret;//创建句柄是否成功标志
    struct timeval tv;
	
	//输入两张人面图片进行比对  
    if( argc != 3 ){
        printf("\nUsage: mser_sample <path_to_person1_image> <path_to_person2_image>\n");
        return -1;
    }
    /*************** Creat Handle ***************/
	//创建三大句柄  
    // create a face detection handle 创建一个人脸检测对象 
    ret = rockx_create(&face_det_handle, ROCKX_MODULE_FACE_DETECTION, NULL, 0);
    if (ret != ROCKX_RET_SUCCESS) {
        printf("init rockx module ROCKX_MODULE_FACE_DETECTION error %d\n", ret);
        return -1;
    }
    
    // create a face landmark handle创建一个人脸关键点检测句柄
    ret = rockx_create(&face_5landmarks_handle, ROCKX_MODULE_FACE_LANDMARK_5, NULL, 0);
    if (ret != ROCKX_RET_SUCCESS) {
        printf("init rockx module ROCKX_MODULE_FACE_LANDMARK_68 error %d\n", ret);
        return -1;
    }

    // create a face recognize handle 创建一个人脸识别模块 
    ret = rockx_create(&face_recognize_handle, ROCKX_MODULE_FACE_RECOGNIZE, NULL, 0);
    if (ret != ROCKX_RET_SUCCESS) {
        printf("init rockx module ROCKX_MODULE_FACE_LANDMARK_68 error %d\n", ret);
        return -1;
    }
   //流程： 1.人面的检测 -》 2.人面的定位  -》 3.人面的特征值提取 
   
    //创建两个人脸特征值对象
    //存放人脸特征值
    rockx_face_feature_t out_feature1;
    rockx_face_feature_t out_feature2;
    memset(&out_feature1, 0, sizeof(rockx_face_feature_t));
    memset(&out_feature2, 0, sizeof(rockx_face_feature_t));

    // 获取图片路径
    const char *img_path1 = argv[1];
    const char *img_path2 = argv[2];

    // 读取原始图片数据
    rockx_image_t input_image1;
    rockx_image_read(img_path1, &input_image1, 1);

    rockx_image_t input_image2;
    rockx_image_read(img_path2, &input_image2, 1);

	//运行人面特征值提取函数  
    run_face_recognize(&input_image1, &out_feature1);
    run_face_recognize(&input_image2, &out_feature2);

    float similarity;
	//对比两个特征值，获取相似度 
    rockx_face_feature_similarity(&out_feature1, &out_feature2, &similarity);
    printf("similarity is %f\n",similarity);

    //如果这个浮点型是小于 1 的，那么就是相似度高，是属于一张图
    //如果这个浮点型是大于 1 的，那么就是相似度低，完全是两张图

    //释放handle
    rockx_destroy(face_det_handle);
    rockx_destroy(face_5landmarks_handle);
    rockx_destroy(face_recognize_handle);
    return 0;
}



/*
编译命令：aarch64-linux-gnu-g++  rockx_face_recognition.cpp   -o main   -I   ./rockx-rk1808-Linux/include  -L./rockx-rk1808-Linux/lib64   -lrockx  -lrknn_api
*/
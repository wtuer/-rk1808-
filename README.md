# 人脸识别打卡系统

这是一个基于瑞芯微 RockX SDK 的人脸识别打卡项目，适用于 RK1808 平台。

## 项目功能

- 摄像头实时预览与人脸检测
- 人脸录入与姓名保存
- 上班打卡、下班打卡识别
- 已录入人脸查看
- 识别失败时联动蜂鸣器和 LED 报警

## 主要文件

- `final.c`：打卡系统主程序，包含界面、摄像头、触摸和识别流程
- `rockx_face_recognition.c`：RockX 人脸检测、对齐和特征提取示例
- `linux_c/`：一些 Linux 设备与文件操作示例代码
- `rockx-rk1808-Linux/`：RockX SDK 头文件与库文件

## 编译说明

在 RK1808 交叉编译环境下，可参考下面的命令编译主程序：

```bash
aarch64-linux-gcc final.c -o final \
  -I./rockx-rk1808-Linux/include \
  -L./rockx-rk1808-Linux/lib64 -lrockx -lrknn_api \
  -L. -lDRMwrap -ldrm
```

如果要编译人脸识别示例程序，可参考 `rockx_face_recognition.c` 中的注释命令。

## 运行前准备

- 目标板已部署 RockX 运行环境
- 摄像头设备路径、蜂鸣器、LED 设备节点与代码中的配置一致
- 屏幕分辨率与 UI 资源匹配，当前界面资源按 `1024x600` 设计

## 本次未纳入仓库的内容

- `generate_ui.py`
- `generate_ui2.py`
- `generate_ui3.py`
- `ppt_project_report.js`
- `人脸识别打卡系统项目汇报.pptx`

这些文件属于 UI 生成脚本或汇报材料，不放入项目代码仓库。

from PIL import Image, ImageDraw, ImageFont

W, H = 1024, 600

# 与 UI3 黑金商务风一致
dark = (18, 18, 20)
gold = (210, 175, 90)
text_white = (240, 240, 240)
text_gray = (160, 160, 160)

img = Image.new('RGB', (W, H), dark)
draw = ImageDraw.Draw(img)

try:
    font_title = ImageFont.truetype("msyh.ttc", 36)
    font_hint = ImageFont.truetype("msyh.ttc", 20)
    font_small = ImageFont.truetype("msyh.ttc", 16)
except:
    font_title = ImageFont.load_default()
    font_hint = ImageFont.load_default()
    font_small = ImageFont.load_default()

# 中央面板
panel_x, panel_y = 262, 180
panel_w, panel_h = 500, 240
draw.rounded_rectangle([panel_x, panel_y, panel_x + panel_w, panel_y + panel_h], radius=12, fill=(28, 28, 32), outline=gold, width=2)

# 标题
draw.text((W // 2, panel_y + 50), "正在录入人脸", fill=gold, font=font_title, anchor="mm")

# 提示
draw.text((W // 2, panel_y + 110), "请在串口终端输入人脸数据姓名", fill=text_white, font=font_hint, anchor="mm")
draw.text((W // 2, panel_y + 160), "输入完成后按回车键", fill=text_gray, font=font_small, anchor="mm")

img.save("name_prompt.bmp")
print("已生成 name_prompt.bmp (1024x600)")
